#include "file/AudioTags.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace rigkit {
namespace audio {

namespace {

const char* kGenres[] = {
	"Blues",
	"Classic Rock",
	"Country",
	"Dance",
	"Disco",
	"Funk",
	"Grunge",
	"Hip-Hop",
	"Jazz",
	"Metal",
	"New Age",
	"Oldies",
	"Other",
	"Pop",
	"R&B",
	"Rap",
	"Reggae",
	"Rock",
	"Techno",
	"Industrial",
	"Alternative",
	"Ska",
	"Death Metal",
	"Pranks",
	"Soundtrack",
	"Euro-Techno",
	"Ambient",
	"Trip-Hop",
	"Vocal",
	"Jazz+Funk",
	"Fusion",
	"Trance",
	"Classical",
	"Instrumental",
	"Acid",
	"House",
	"Game",
	"Sound Clip",
	"Gospel",
	"Noise",
	"AlternRock",
	"Bass",
	"Soul",
	"Punk",
	"Space",
	"Meditative",
	"Instrumental Pop",
	"Instrumental Rock",
	"Ethnic",
	"Gothic",
	"Darkwave",
	"Techno-Industrial",
	"Electronic",
	"Pop-Folk",
	"Eurodance",
	"Dream",
	"Southern Rock",
	"Comedy",
	"Cult",
	"Gangsta",
	"Top 40",
	"Christian Rap",
	"Pop/Funk",
	"Jungle",
	"Native American",
	"Cabaret",
	"New Wave",
	"Psychadelic",
	"Rave",
	"Showtunes",
	"Trailer",
	"Lo-Fi",
	"Tribal",
	"Acid Punk",
	"Acid Jazz",
	"Polka",
	"Retro",
	"Musical",
	"Rock & Roll",
	"Hard Rock",
};

const char* genreName(int id) {
	if (id < 0 || id >= static_cast<int>(sizeof(kGenres) / sizeof(kGenres[0]))) {
		return nullptr;
	}
	return kGenres[id];
}

void fillIfEmpty(std::string& dst, const std::string& src) {
	if (dst.empty() && !src.empty()) {
		dst = src;
	}
}

std::string latin1ToUtf8(const unsigned char* p, size_t n) {
	std::string out;
	out.reserve(n);
	for (size_t i = 0; i < n; ++i) {
		if (p[i] == 0) {
			break;
		}
		if (p[i] < 0x80) {
			out.push_back(static_cast<char>(p[i]));
		} else {
			out.push_back(static_cast<char>(0xc0 | (p[i] >> 6)));
			out.push_back(static_cast<char>(0x80 | (p[i] & 0x3f)));
		}
	}
	return out;
}

std::string utf16ToUtf8(const unsigned char* p, size_t n, bool bigEndian) {
	size_t i = 0;
	if (n >= 2) {
		if (p[0] == 0xfe && p[1] == 0xff) {
			bigEndian = true;
			i = 2;
		} else if (p[0] == 0xff && p[1] == 0xfe) {
			bigEndian = false;
			i = 2;
		}
	}
	std::string out;
	while (i + 1 < n) {
		const uint16_t c = bigEndian ? static_cast<uint16_t>((p[i] << 8) | p[i + 1])
									 : static_cast<uint16_t>(p[i] | (p[i + 1] << 8));
		i += 2;
		if (c == 0) {
			break;
		}
		if (c < 0x80) {
			out.push_back(static_cast<char>(c));
		} else if (c < 0x800) {
			out.push_back(static_cast<char>(0xc0 | (c >> 6)));
			out.push_back(static_cast<char>(0x80 | (c & 0x3f)));
		} else {
			out.push_back(static_cast<char>(0xe0 | (c >> 12)));
			out.push_back(static_cast<char>(0x80 | ((c >> 6) & 0x3f)));
			out.push_back(static_cast<char>(0x80 | (c & 0x3f)));
		}
	}
	return out;
}

std::string decodeText(const unsigned char* p, size_t n) {
	if (n == 0) {
		return {};
	}
	const unsigned char enc = p[0];
	++p;
	--n;
	if (enc == 0) {
		return latin1ToUtf8(p, n);
	}
	if (enc == 3) {
		std::string s(reinterpret_cast<const char*>(p), n);
		const auto z = s.find('\0');
		if (z != std::string::npos) {
			s.resize(z);
		}
		return s;
	}
	if (enc == 1 || enc == 2) {
		return utf16ToUtf8(p, n, enc == 2);
	}
	return latin1ToUtf8(p, n);
}

std::string decodeComment(const unsigned char* p, size_t n) {
	if (n < 4) {
		return {};
	}
	const unsigned char enc = p[0];
	p += 4; // encoding + language
	n -= 4;
	if (enc == 1 || enc == 2) {
		// UTF-16 short description ends on a 16-bit NUL.
		size_t i = 0;
		if (n >= 2 && ((p[0] == 0xff && p[1] == 0xfe) || (p[0] == 0xfe && p[1] == 0xff))) {
			i = 2;
		}
		while (i + 1 < n && !(p[i] == 0 && p[i + 1] == 0)) {
			i += 2;
		}
		if (i + 1 < n) {
			i += 2;
		}
		return utf16ToUtf8(p + i, n - i, enc == 2);
	}
	size_t i = 0;
	while (i < n && p[i] != 0) {
		++i;
	}
	if (i < n) {
		++i;
	}
	if (enc == 3) {
		std::string s(reinterpret_cast<const char*>(p + i), n - i);
		const auto z = s.find('\0');
		if (z != std::string::npos) {
			s.resize(z);
		}
		return s;
	}
	return latin1ToUtf8(p + i, n - i);
}

void applyGenre(AudioTags& tags, std::string raw) {
	if (raw.empty()) {
		return;
	}
	if (raw.front() == '(') {
		const auto close = raw.find(')');
		if (close != std::string::npos) {
			const int id = std::atoi(raw.c_str() + 1);
			if (const char* name = genreName(id)) {
				tags.genre = name;
				return;
			}
			raw = raw.substr(close + 1);
		}
	}
	if (!raw.empty() &&
		std::all_of(raw.begin(), raw.end(), [](unsigned char c) { return std::isdigit(c); })) {
		if (const char* name = genreName(std::atoi(raw.c_str()))) {
			tags.genre = name;
			return;
		}
	}
	if (tags.genre.empty()) {
		tags.genre = std::move(raw);
	}
}

void applyYear(AudioTags& tags, std::string raw) {
	if (raw.size() >= 4) {
		raw.resize(4);
	}
	fillIfEmpty(tags.year, raw);
}

void applyFrame(AudioTags& tags, const char* id, const unsigned char* payload, size_t n,
				bool comment) {
	const std::string text = comment ? decodeComment(payload, n) : decodeText(payload, n);
	if (std::strcmp(id, "TIT2") == 0 || std::strcmp(id, "TT2") == 0) {
		fillIfEmpty(tags.title, text);
	} else if (std::strcmp(id, "TPE1") == 0 || std::strcmp(id, "TP1") == 0) {
		fillIfEmpty(tags.artist, text);
	} else if (std::strcmp(id, "TALB") == 0 || std::strcmp(id, "TAL") == 0) {
		fillIfEmpty(tags.album, text);
	} else if (std::strcmp(id, "TDRC") == 0 || std::strcmp(id, "TYER") == 0 ||
			   std::strcmp(id, "TYE") == 0) {
		applyYear(tags, text);
	} else if (std::strcmp(id, "TCON") == 0 || std::strcmp(id, "TCO") == 0) {
		applyGenre(tags, text);
	} else if (std::strcmp(id, "COMM") == 0 || std::strcmp(id, "COM") == 0) {
		fillIfEmpty(tags.comment, text);
	}
}

uint32_t syncsafe(const unsigned char* b) {
	return (static_cast<uint32_t>(b[0] & 0x7f) << 21) | (static_cast<uint32_t>(b[1] & 0x7f) << 14) |
		   (static_cast<uint32_t>(b[2] & 0x7f) << 7) | static_cast<uint32_t>(b[3] & 0x7f);
}

uint32_t be32(const unsigned char* b) {
	return (static_cast<uint32_t>(b[0]) << 24) | (static_cast<uint32_t>(b[1]) << 16) |
		   (static_cast<uint32_t>(b[2]) << 8) | static_cast<uint32_t>(b[3]);
}

void readId3v2(std::istream& in, AudioTags& tags) {
	unsigned char hdr[10];
	in.read(reinterpret_cast<char*>(hdr), 10);
	if (in.gcount() != 10 || std::memcmp(hdr, "ID3", 3) != 0) {
		in.clear();
		in.seekg(0);
		return;
	}
	const int major = hdr[3];
	const uint32_t size = syncsafe(hdr + 6);
	if (size == 0 || size > 16u * 1024u * 1024u) {
		return;
	}
	std::vector<unsigned char> body(size);
	in.read(reinterpret_cast<char*>(body.data()), static_cast<std::streamsize>(size));
	if (static_cast<uint32_t>(in.gcount()) < size) {
		body.resize(static_cast<size_t>(in.gcount()));
	}

	size_t i = 0;
	// Skip extended header when present (v2.3/v2.4 flag bit 6).
	if ((hdr[5] & 0x40) && body.size() >= 4 && major >= 3) {
		const uint32_t ext = major >= 4 ? syncsafe(body.data()) : be32(body.data());
		if (ext < body.size()) {
			i = ext;
		}
	}

	while (i + 6 < body.size()) {
		if (body[i] == 0) {
			break;
		}
		if (major >= 3) {
			if (i + 10 > body.size()) {
				break;
			}
			char id[5] = {};
			std::memcpy(id, &body[i], 4);
			const uint32_t frameSize = major >= 4 ? syncsafe(&body[i + 4]) : be32(&body[i + 4]);
			const unsigned char flags1 = body[i + 8];
			const unsigned char flags0 = body[i + 9];
			i += 10;
			if (frameSize == 0 || i + frameSize > body.size()) {
				break;
			}
			const bool skip = (major >= 4) ? ((flags0 & 0x0c) != 0) : ((flags1 & 0xc0) != 0);
			if (!skip) {
				const bool comment = std::strcmp(id, "COMM") == 0;
				if (id[0] == 'T' || comment) {
					applyFrame(tags, id, &body[i], frameSize, comment);
				}
			}
			i += frameSize;
		} else {
			char id[4] = {};
			std::memcpy(id, &body[i], 3);
			const uint32_t frameSize = (static_cast<uint32_t>(body[i + 3]) << 16) |
									   (static_cast<uint32_t>(body[i + 4]) << 8) |
									   static_cast<uint32_t>(body[i + 5]);
			i += 6;
			if (frameSize == 0 || i + frameSize > body.size()) {
				break;
			}
			const bool comment = std::strcmp(id, "COM") == 0;
			if (id[0] == 'T' || comment) {
				applyFrame(tags, id, &body[i], frameSize, comment);
			}
			i += frameSize;
		}
	}
}

std::string trimId3v1(const char* p, size_t n) {
	std::string s(p, n);
	while (!s.empty() && (s.back() == ' ' || s.back() == '\0')) {
		s.pop_back();
	}
	return s;
}

void readId3v1(std::istream& in, AudioTags& tags) {
	in.clear();
	in.seekg(-128, std::ios::end);
	if (!in) {
		return;
	}
	char tag[128];
	in.read(tag, 128);
	if (in.gcount() != 128 || std::memcmp(tag, "TAG", 3) != 0) {
		return;
	}
	fillIfEmpty(tags.title, trimId3v1(tag + 3, 30));
	fillIfEmpty(tags.artist, trimId3v1(tag + 33, 30));
	fillIfEmpty(tags.album, trimId3v1(tag + 63, 30));
	fillIfEmpty(tags.year, trimId3v1(tag + 93, 4));
	fillIfEmpty(tags.comment, trimId3v1(tag + 97, 30));
	if (tags.genre.empty()) {
		if (const char* name = genreName(static_cast<unsigned char>(tag[127]))) {
			tags.genre = name;
		}
	}
}

std::string lowerExt(const std::string& path) {
	auto dot = path.find_last_of('.');
	if (dot == std::string::npos) {
		return {};
	}
	std::string e = path.substr(dot);
	for (char& c : e) {
		c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	}
	return e;
}

void writeU32le(std::vector<unsigned char>& b, uint32_t v) {
	b.push_back(static_cast<unsigned char>(v & 0xff));
	b.push_back(static_cast<unsigned char>((v >> 8) & 0xff));
	b.push_back(static_cast<unsigned char>((v >> 16) & 0xff));
	b.push_back(static_cast<unsigned char>((v >> 24) & 0xff));
}

void appendChunk(std::vector<unsigned char>& b, const char id[4], const std::string& text) {
	b.insert(b.end(), id, id + 4);
	const uint32_t n = static_cast<uint32_t>(text.size() + 1);
	writeU32le(b, n);
	b.insert(b.end(), text.begin(), text.end());
	b.push_back(0);
	if (n & 1u) {
		b.push_back(0);
	}
}

bool writeWavListInfo(const std::string& path, const AudioTags& tags) {
	std::ifstream in(path, std::ios::binary);
	if (!in) {
		return false;
	}
	std::vector<unsigned char> file((std::istreambuf_iterator<char>(in)),
									std::istreambuf_iterator<char>());
	in.close();
	if (file.size() < 12 || std::memcmp(file.data(), "RIFF", 4) != 0) {
		return false;
	}
	std::vector<unsigned char> list;
	list.insert(list.end(), {'L', 'I', 'S', 'T'});
	writeU32le(list, 0);
	list.insert(list.end(), {'I', 'N', 'F', 'O'});
	if (!tags.title.empty()) {
		appendChunk(list, "INAM", tags.title);
	}
	if (!tags.artist.empty()) {
		appendChunk(list, "IART", tags.artist);
	}
	if (!tags.album.empty()) {
		appendChunk(list, "IPRD", tags.album);
	}
	if (!tags.year.empty()) {
		appendChunk(list, "ICRD", tags.year);
	}
	if (!tags.genre.empty()) {
		appendChunk(list, "IGNR", tags.genre);
	}
	if (!tags.comment.empty()) {
		appendChunk(list, "ICMT", tags.comment);
	}
	if (list.size() <= 12) {
		return true;
	}
	const uint32_t payload = static_cast<uint32_t>(list.size() - 8);
	list[4] = static_cast<unsigned char>(payload & 0xff);
	list[5] = static_cast<unsigned char>((payload >> 8) & 0xff);
	list[6] = static_cast<unsigned char>((payload >> 16) & 0xff);
	list[7] = static_cast<unsigned char>((payload >> 24) & 0xff);

	size_t insertAt = 12;
	size_t i = 12;
	while (i + 8 <= file.size()) {
		const uint32_t sz =
			static_cast<uint32_t>(file[i + 4]) | (static_cast<uint32_t>(file[i + 5]) << 8) |
			(static_cast<uint32_t>(file[i + 6]) << 16) | (static_cast<uint32_t>(file[i + 7]) << 24);
		if (std::memcmp(&file[i], "data", 4) == 0) {
			insertAt = i;
			break;
		}
		i += 8 + static_cast<size_t>(sz) + (sz & 1u);
	}
	file.insert(file.begin() + static_cast<std::ptrdiff_t>(insertAt), list.begin(), list.end());
	const uint32_t riff = static_cast<uint32_t>(file.size() - 8);
	file[4] = static_cast<unsigned char>(riff & 0xff);
	file[5] = static_cast<unsigned char>((riff >> 8) & 0xff);
	file[6] = static_cast<unsigned char>((riff >> 16) & 0xff);
	file[7] = static_cast<unsigned char>((riff >> 24) & 0xff);
	std::ofstream out(path, std::ios::binary | std::ios::trunc);
	out.write(reinterpret_cast<const char*>(file.data()),
			  static_cast<std::streamsize>(file.size()));
	return static_cast<bool>(out);
}

std::vector<unsigned char> id3v2Tag(const AudioTags& tags) {
	auto frame = [](const char id[4], const std::string& text) {
		std::vector<unsigned char> f;
		if (text.empty()) {
			return f;
		}
		f.insert(f.end(), id, id + 4);
		const uint32_t size = static_cast<uint32_t>(text.size() + 2);
		f.push_back(static_cast<unsigned char>((size >> 24) & 0xff));
		f.push_back(static_cast<unsigned char>((size >> 16) & 0xff));
		f.push_back(static_cast<unsigned char>((size >> 8) & 0xff));
		f.push_back(static_cast<unsigned char>(size & 0xff));
		f.push_back(0);
		f.push_back(0);
		f.push_back(0); // encoding latin-1
		f.insert(f.end(), text.begin(), text.end());
		f.push_back(0);
		return f;
	};
	std::vector<unsigned char> body;
	auto add = [&](std::vector<unsigned char> f) { body.insert(body.end(), f.begin(), f.end()); };
	add(frame("TIT2", tags.title));
	add(frame("TPE1", tags.artist));
	add(frame("TALB", tags.album));
	add(frame("TYER", tags.year));
	add(frame("TCON", tags.genre));
	if (!tags.comment.empty()) {
		std::vector<unsigned char> f;
		f.insert(f.end(), {'C', 'O', 'M', 'M'});
		const uint32_t size = static_cast<uint32_t>(tags.comment.size() + 5);
		f.push_back(static_cast<unsigned char>((size >> 24) & 0xff));
		f.push_back(static_cast<unsigned char>((size >> 16) & 0xff));
		f.push_back(static_cast<unsigned char>((size >> 8) & 0xff));
		f.push_back(static_cast<unsigned char>(size & 0xff));
		f.push_back(0);
		f.push_back(0);
		f.push_back(0);
		f.insert(f.end(), {'e', 'n', 'g'});
		f.push_back(0);
		f.insert(f.end(), tags.comment.begin(), tags.comment.end());
		add(std::move(f));
	}
	std::vector<unsigned char> tag;
	tag.insert(tag.end(), {'I', 'D', '3', 3, 0, 0});
	const uint32_t sz = static_cast<uint32_t>(body.size());
	tag.push_back(static_cast<unsigned char>((sz >> 21) & 0x7f));
	tag.push_back(static_cast<unsigned char>((sz >> 14) & 0x7f));
	tag.push_back(static_cast<unsigned char>((sz >> 7) & 0x7f));
	tag.push_back(static_cast<unsigned char>(sz & 0x7f));
	tag.insert(tag.end(), body.begin(), body.end());
	return tag;
}

bool writeMp3Id3(const std::string& path, const AudioTags& tags) {
	std::ifstream in(path, std::ios::binary);
	if (!in) {
		return false;
	}
	std::vector<unsigned char> file((std::istreambuf_iterator<char>(in)),
									std::istreambuf_iterator<char>());
	in.close();
	if (file.size() >= 10 && std::memcmp(file.data(), "ID3", 3) == 0) {
		const uint32_t sz = (static_cast<uint32_t>(file[6] & 0x7f) << 21) |
							(static_cast<uint32_t>(file[7] & 0x7f) << 14) |
							(static_cast<uint32_t>(file[8] & 0x7f) << 7) |
							static_cast<uint32_t>(file[9] & 0x7f);
		const size_t skip = 10 + static_cast<size_t>(sz);
		if (skip <= file.size()) {
			file.erase(file.begin(), file.begin() + static_cast<std::ptrdiff_t>(skip));
		}
	}
	const auto tag = id3v2Tag(tags);
	file.insert(file.begin(), tag.begin(), tag.end());
	std::ofstream out(path, std::ios::binary | std::ios::trunc);
	out.write(reinterpret_cast<const char*>(file.data()),
			  static_cast<std::streamsize>(file.size()));
	return static_cast<bool>(out);
}

bool writeFlacComment(const std::string& path, const AudioTags& tags) {
	std::ifstream in(path, std::ios::binary);
	if (!in) {
		return false;
	}
	std::vector<unsigned char> file((std::istreambuf_iterator<char>(in)),
									std::istreambuf_iterator<char>());
	in.close();
	if (file.size() < 42 || std::memcmp(file.data(), "fLaC", 4) != 0) {
		return false;
	}
	std::string vendor = "WaveTape";
	std::vector<std::string> comments;
	auto add = [&](const char* key, const std::string& v) {
		if (!v.empty()) {
			comments.push_back(std::string(key) + "=" + v);
		}
	};
	add("TITLE", tags.title);
	add("ARTIST", tags.artist);
	add("ALBUM", tags.album);
	add("DATE", tags.year);
	add("GENRE", tags.genre);
	add("COMMENT", tags.comment);
	std::vector<unsigned char> block;
	auto u32 = [&](uint32_t v) {
		block.push_back(static_cast<unsigned char>(v & 0xff));
		block.push_back(static_cast<unsigned char>((v >> 8) & 0xff));
		block.push_back(static_cast<unsigned char>((v >> 16) & 0xff));
		block.push_back(static_cast<unsigned char>((v >> 24) & 0xff));
	};
	u32(static_cast<uint32_t>(vendor.size()));
	block.insert(block.end(), vendor.begin(), vendor.end());
	u32(static_cast<uint32_t>(comments.size()));
	for (const auto& c : comments) {
		u32(static_cast<uint32_t>(c.size()));
		block.insert(block.end(), c.begin(), c.end());
	}
	if (file[4] & 0x80) {
		file[4] = static_cast<unsigned char>(file[4] & 0x7f);
	}
	std::vector<unsigned char> hdr;
	hdr.push_back(0x84); // last, VORBIS_COMMENT
	const uint32_t sz = static_cast<uint32_t>(block.size());
	hdr.push_back(static_cast<unsigned char>((sz >> 16) & 0xff));
	hdr.push_back(static_cast<unsigned char>((sz >> 8) & 0xff));
	hdr.push_back(static_cast<unsigned char>(sz & 0xff));
	file.insert(file.begin() + 42, hdr.begin(), hdr.end());
	file.insert(file.begin() + 46, block.begin(), block.end());
	std::ofstream out(path, std::ios::binary | std::ios::trunc);
	out.write(reinterpret_cast<const char*>(file.data()),
			  static_cast<std::streamsize>(file.size()));
	return static_cast<bool>(out);
}

} // namespace

AudioTags readTags(const std::string& path) {
	AudioTags tags;
	std::ifstream in(path, std::ios::binary);
	if (!in) {
		return tags;
	}
	readId3v2(in, tags);
	readId3v1(in, tags);
	return tags;
}

bool writeTags(const std::string& path, const AudioTags& tags) {
	const std::string ext = lowerExt(path);
	if (ext == ".wav") {
		return writeWavListInfo(path, tags);
	}
	if (ext == ".mp3") {
		return writeMp3Id3(path, tags);
	}
	if (ext == ".flac") {
		return writeFlacComment(path, tags);
	}
	return false;
}

} // namespace audio
} // namespace rigkit

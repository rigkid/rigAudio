#include "AudioTags.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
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
	if (!raw.empty() && std::all_of(raw.begin(), raw.end(),
									[](unsigned char c) { return std::isdigit(c); })) {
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

} // namespace audio
} // namespace rigkit

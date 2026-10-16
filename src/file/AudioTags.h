/**
 * @file
 * @brief ID3v2 / ID3v1 tags from an audio file path.
 */
#pragma once

#include <string>

namespace rigkit {
namespace audio {

/**
 * @brief Song tags read from ID3v2 (preferred) or ID3v1.
 * @details Empty strings mean the file had no such frame. Decode / playback
 * stay on AudioFile - this is display data only.
 */
struct AudioTags {
	std::string title;
	std::string artist;
	std::string album;
	std::string year;
	std::string genre;
	std::string comment;

	/** @brief True when at least one field is non-empty. */
	bool any() const {
		return !title.empty() || !artist.empty() || !album.empty() || !year.empty() ||
			   !genre.empty() || !comment.empty();
	}
};

/**
 * @brief Read ID3v2 text frames, then fill blanks from ID3v1.
 * @return Empty tags when the path cannot be opened or has no tag block.
 */
AudioTags readTags(const std::string& path);

/**
 * @brief Write tags for WAV (LIST INFO), FLAC (Vorbis comment), or MP3 (ID3v2).
 * @return False when the path cannot be updated.
 */
bool writeTags(const std::string& path, const AudioTags& tags);

} // namespace audio
} // namespace rigkit

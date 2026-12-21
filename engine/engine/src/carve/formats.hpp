#pragma once
#include <vector>
#include "../fs/types.hpp"
#include "source.hpp"
#include <cstdint>
#include <string>

namespace arsh {

enum class FileType {
    Unknown = 0, JPG, PNG, GIF, BMP, TIFF, PDF, DOC, XLS, PPT, OLE, DOCX, XLSX, PPTX, ZIP,
    RAR, SEVENZ, MP4, MOV, AVI, MKV, MP3, WAV, TXT, COUNT
};

const char* type_ext(FileType t);          // "jpg"
const char* type_label(FileType t);        // "JPEG image"
FileType type_from_extension(const std::string& file_name);
FileType type_from_ext_token(const std::string& ext); // "jpg", "docx" ...

struct Validation {
    Verification verdict = Verification::NotChecked;
    FileType type = FileType::Unknown;  // refined type (e.g. ZIP -> DOCX)
    uint64_t length = 0;                // length determined from structure, 0 = unknown
    int confidence = 0;                 // 0-100
    bool fragmented = false;            // internal inconsistency suggests fragmentation
    bool size_estimated = false;        // no end marker; size is a best estimate
    std::string note;
};

// Recognises a file signature at the start of `head` (>= 16 bytes useful).
FileType match_signature(const uint8_t* head, size_t len);

// Validates the structure of a file of (claimed) type `t` starting at byte 0
// of `src`, reading no further than `max_len`. When `t` is Unknown the type is
// detected from the signature. Never throws on malformed data.
Validation validate_file(FileType t, Source& src, uint64_t max_len);

// Light XML completeness check (balanced tags) used for OOXML parts.
bool xml_well_formed(const std::vector<uint8_t>& xml);

// Default maximum carve size per type.
uint64_t default_max_size(FileType t);

} // namespace arsh

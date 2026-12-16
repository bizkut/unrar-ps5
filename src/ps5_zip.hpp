#ifndef PS5_ZIP_HPP
#define PS5_ZIP_HPP

#include "ps5_common.hpp"

#include <string>

// Extracts (or with TestOnly=true, verifies CRCs without writing) a .zip
// archive using the bundled miniz inflater. Supports Stored and Deflate
// entries and ZIP64. Encrypted entries and split .z01 sets are not supported.
Ps5ArchiveResult RunZipExtract(const std::string &ArchivePath,
                               const std::string &DestPath,bool TestOnly);

bool GetZipInfo(const std::string &ArchivePath,Ps5ArchiveInfo &Info);

#endif

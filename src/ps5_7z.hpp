#ifndef PS5_7Z_HPP
#define PS5_7Z_HPP

#include "rar.hpp"
#include "ps5_common.hpp"

#include <string>

// Extracts (or with TestOnly=true, verifies without writing) a .7z or
// .7z.001 multipart archive.
Ps5ArchiveResult Run7zExtract(const std::string &ArchivePath,
                              const std::string &DestPath,
                              const std::string &Password,
                              uint Threads,bool TestOnly);

// Lists the archive and sums the unpacked size. Returns false and fills
// Info.open on failure.
bool Get7zInfo(const std::string &ArchivePath,const std::string &Password,Ps5ArchiveInfo &Info);

#endif

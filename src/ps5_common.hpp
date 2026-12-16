#ifndef PS5_COMMON_HPP
#define PS5_COMMON_HPP

// Shared result/error model for the RAR, 7z and ZIP engines of the payload.
// Numeric "erar" values follow the UnRAR library (dll.hpp) ERAR_* codes so the
// log can be matched against UnRAR documentation. Payload-only conditions
// (NO_SPACE, NO_FILES, ...) use erar=0.

#include <set>
#include <string>
#include <stdint.h>

enum Ps5Error
{
  PS5E_NONE=0,
  PS5E_BAD_DATA,          // CRC / checksum mismatch or corrupt compressed data.
  PS5E_BAD_PASSWORD,      // Password given but wrong.
  PS5E_MISSING_PASSWORD,  // Archive is encrypted and no password configured.
  PS5E_MISSING_VOLUME,    // A volume of a multipart archive is missing.
  PS5E_BAD_ARCHIVE,       // Broken/truncated headers, not an archive.
  PS5E_UNKNOWN_FORMAT,    // Unsupported method/format/encryption.
  PS5E_NO_MEMORY,
  PS5E_CREATE,            // Cannot create output file/dir.
  PS5E_WRITE,             // Write error.
  PS5E_READ,              // Read error on the archive.
  PS5E_NO_SPACE,          // Not enough free space (precheck or ENOSPC).
  PS5E_NO_FILES,          // Nothing was extracted.
  PS5E_UNKNOWN
};

// UnRAR exit codes (errhnd.hpp RAR_EXIT), duplicated so engines that do not
// include rar.hpp can use them.
enum
{
  PS5X_SUCCESS=0, PS5X_WARNING=1, PS5X_FATAL=2, PS5X_CRC=3, PS5X_LOCK=4,
  PS5X_WRITE=5, PS5X_OPEN=6, PS5X_USERERROR=7, PS5X_MEMORY=8, PS5X_CREATE=9,
  PS5X_NOFILES=10, PS5X_BADPWD=11, PS5X_READ=12, PS5X_BADARC=13
};

static inline const char *Ps5ErrorName(Ps5Error E)
{
  switch(E)
  {
    case PS5E_NONE: return "none";
    case PS5E_BAD_DATA: return "ERAR_BAD_DATA";
    case PS5E_BAD_PASSWORD: return "ERAR_BAD_PASSWORD";
    case PS5E_MISSING_PASSWORD: return "ERAR_MISSING_PASSWORD";
    case PS5E_MISSING_VOLUME: return "ERAR_EOPEN";
    case PS5E_BAD_ARCHIVE: return "ERAR_BAD_ARCHIVE";
    case PS5E_UNKNOWN_FORMAT: return "ERAR_UNKNOWN_FORMAT";
    case PS5E_NO_MEMORY: return "ERAR_NO_MEMORY";
    case PS5E_CREATE: return "ERAR_ECREATE";
    case PS5E_WRITE: return "ERAR_EWRITE";
    case PS5E_READ: return "ERAR_EREAD";
    case PS5E_NO_SPACE: return "NO_SPACE";
    case PS5E_NO_FILES: return "NO_FILES";
    default: return "ERAR_UNKNOWN";
  }
}

static inline int Ps5ErrorErar(Ps5Error E)
{
  switch(E)
  {
    case PS5E_NONE: return 0;
    case PS5E_BAD_DATA: return 12;
    case PS5E_BAD_PASSWORD: return 24;
    case PS5E_MISSING_PASSWORD: return 22;
    case PS5E_MISSING_VOLUME: return 15;
    case PS5E_BAD_ARCHIVE: return 13;
    case PS5E_UNKNOWN_FORMAT: return 14;
    case PS5E_NO_MEMORY: return 11;
    case PS5E_CREATE: return 16;
    case PS5E_WRITE: return 19;
    case PS5E_READ: return 18;
    case PS5E_NO_SPACE: return 0;
    case PS5E_NO_FILES: return 0;
    default: return 21;
  }
}

// Process/queue exit code (RAR_EXIT style) used for code=.
static inline int Ps5ErrorExitCode(Ps5Error E)
{
  switch(E)
  {
    case PS5E_NONE: return PS5X_SUCCESS;
    case PS5E_BAD_DATA: return PS5X_CRC;
    case PS5E_BAD_PASSWORD:
    case PS5E_MISSING_PASSWORD: return PS5X_BADPWD;
    case PS5E_MISSING_VOLUME: return PS5X_OPEN;
    case PS5E_BAD_ARCHIVE: return PS5X_BADARC;
    case PS5E_NO_MEMORY: return PS5X_MEMORY;
    case PS5E_CREATE: return PS5X_CREATE;
    case PS5E_WRITE:
    case PS5E_NO_SPACE: return PS5X_WRITE;
    case PS5E_READ: return PS5X_READ;
    case PS5E_NO_FILES: return PS5X_NOFILES;
    default: return PS5X_FATAL;
  }
}

struct Ps5ArchiveResult
{
  int code;                    // RAR_EXIT style exit code.
  Ps5Error error;
  std::string reason;          // Human readable reason.
  std::string failed_file;     // Inner file that failed, when known.
  std::string missing_volume;  // Missing volume path, when known.
  bool encrypted;              // Failing item is encrypted.
  uint64_t processed_bytes;    // Unpacked bytes written/tested.

  Ps5ArchiveResult():code(PS5X_FATAL),error(PS5E_UNKNOWN),encrypted(false),processed_bytes(0) {}

  void SetError(Ps5Error E,const std::string &Reason)
  {
    error=E;
    code=Ps5ErrorExitCode(E);
    reason=Reason;
  }
  void SetSuccess()
  {
    error=PS5E_NONE;
    code=PS5X_SUCCESS;
    reason="success";
  }
};

struct Ps5ArchiveInfo
{
  bool known;                // unpacked_bytes is valid.
  uint64_t unpacked_bytes;
  uint64_t files;
  bool has_param_json;       // Contains */sce_sys/param.json (ZIP precheck).
  bool size_unknown;         // Some entry has no stored size (RAR5 "unknown size").
  std::set<std::string> dup_names; // Member paths present more than once.
  Ps5ArchiveResult open;     // Error from the info pass, if any.
  Ps5ArchiveInfo():known(false),unpacked_bytes(0),files(0),has_param_json(false),size_unknown(false) {}
};

// Saturating add for size sums from untrusted archive headers.
static inline uint64_t Ps5SatAdd(uint64_t A,uint64_t B)
{
  return A>UINT64_MAX-B ? UINT64_MAX:A+B;
}

// Remembers a member path; records it in Info.dup_names when seen before.
static inline void Ps5NoteMemberName(std::set<std::string> &Seen,Ps5ArchiveInfo &Info,const std::string &Name)
{
  if (!Seen.insert(Name).second)
    Info.dup_names.insert(Name);
}

// Set by output streams when a write fails with ENOSPC.
extern int Ps5LastWriteErrno;

// ---- Resume journal (implemented in ps5_payload.cpp) ----
// RelPath is the archive-relative member path as normalized by the engine.
// Returns true if the file was fully extracted and verified in an earlier
// interrupted run and must not be written again.
bool Ps5ResumeShouldSkip(const std::string &RelPath);
// Called after a file has been completely written and closed with a valid
// checksum. Fsyncs the file and appends it to the journal.
void Ps5ResumeFileDone(const std::string &RelPath,const std::string &AbsPath,
                       uint64_t Size,uint32_t Crc,bool HasCrc);
bool Ps5ResumeActive();
// Called when a finished file could not be fsynced: it is not journaled
// (resume would re-extract it). Logged once per archive.
void Ps5ResumeSyncFailed(const std::string &RelPath,int Errno);

// ---- Status for the web page (implemented in ps5_web.cpp) ----
void Ps5StatusAddBytes(uint64_t Count);      // RAR: produced bytes.
void Ps5StatusSetEngineBytes(uint64_t Bytes); // 7z/ZIP: absolute produced bytes.
void Ps5StatusCurrentFile(const std::string &Name);

#endif

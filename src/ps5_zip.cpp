#include "ps5_zip.hpp"

#include "../miniz/miniz.h"

#include <algorithm>
#include <set>
#include <cctype>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <string>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

extern "C" void Ps5UnrarProgress(int Percent);

namespace {

std::string DirNameZ(const std::string &Path)
{
  size_t Pos=Path.find_last_of('/');
  if (Pos==std::string::npos)
    return ".";
  if (Pos==0)
    return "/";
  return Path.substr(0,Pos);
}

std::string JoinPathZ(const std::string &Left,const std::string &Right)
{
  if (Left.empty())
    return Right;
  if (Left[Left.size()-1]=='/')
    return Left+Right;
  return Left+"/"+Right;
}

bool MkdirAllZ(const std::string &Path)
{
  if (Path.empty() || Path=="/")
    return true;
  std::string Cur;
  size_t Pos=Path[0]=='/' ? 1:0;
  if (Path[0]=='/')
    Cur="/";
  while (Pos<=Path.size())
  {
    size_t Next=Path.find('/',Pos);
    std::string Part=Path.substr(Pos,Next==std::string::npos ? std::string::npos:Next-Pos);
    if (!Part.empty())
    {
      if (!Cur.empty() && Cur[Cur.size()-1]!='/')
        Cur+="/";
      Cur+=Part;
      if (mkdir(Cur.c_str(),0777)!=0 && errno!=EEXIST)
        return false;
    }
    if (Next==std::string::npos)
      break;
    Pos=Next+1;
  }
  return true;
}

// Rejects absolute paths, drive letters and ".." components.
bool NormalizeZipMember(const std::string &In,std::string &Out,bool &IsDir)
{
  Out=In;
  for (size_t I=0;I<Out.size();I++)
    if (Out[I]=='\\')
      Out[I]='/';
  IsDir=false;
  while (!Out.empty() && Out[Out.size()-1]=='/')
  {
    Out.erase(Out.size()-1);
    IsDir=true;
  }
  if (Out.empty() || Out[0]=='/')
    return false;
  if (Out.size()>=2 && std::isalpha((unsigned char)Out[0]) && Out[1]==':')
    return false;
  size_t Pos=0;
  std::string Clean;
  while (Pos<=Out.size())
  {
    size_t Next=Out.find('/',Pos);
    std::string Part=Out.substr(Pos,Next==std::string::npos ? std::string::npos:Next-Pos);
    if (Part=="..")
      return false;
    if (!Part.empty() && Part!=".")
    {
      if (!Clean.empty())
        Clean+="/";
      Clean+=Part;
    }
    if (Next==std::string::npos)
      break;
    Pos=Next+1;
  }
  if (Clean.empty())
    return false;
  Out=Clean;
  return true;
}

struct ZipReader
{
  int Fd;
  uint64_t Size;
  int ReadErrno;
  ZipReader():Fd(-1),Size(0),ReadErrno(0) {}
  ~ZipReader() { if (Fd>=0) close(Fd); }
};

size_t ZipReadFunc(void *Opaque,mz_uint64 Ofs,void *Buf,size_t N)
{
  ZipReader *R=(ZipReader *)Opaque;
  size_t Done=0;
  while (Done<N)
  {
    ssize_t Got=pread(R->Fd,(char *)Buf+Done,N-Done,(off_t)(Ofs+Done));
    if (Got<0)
    {
      if (errno==EINTR)
        continue;
      R->ReadErrno=errno;
      break;
    }
    if (Got==0)
      break;
    Done+=(size_t)Got;
  }
  return Done;
}

struct ZipWriter
{
  int Fd;            // -1 in test mode: data is only CRC-checked.
  int WriteErrno;
  uint64_t *Processed;
  uint64_t Total;
};

size_t ZipWriteFunc(void *Opaque,mz_uint64 Ofs,const void *Buf,size_t N)
{
  ZipWriter *W=(ZipWriter *)Opaque;
  if (W->Fd>=0)
  {
    size_t Done=0;
    while (Done<N)
    {
      ssize_t Put=write(W->Fd,(const char *)Buf+Done,N-Done);
      if (Put<0)
      {
        if (errno==EINTR)
          continue;
        W->WriteErrno=errno;
        Ps5LastWriteErrno=errno;
        return Done;
      }
      Done+=(size_t)Put;
    }
  }
  *W->Processed+=N;
  Ps5StatusSetEngineBytes(*W->Processed);
  if (W->Total>0)
    Ps5UnrarProgress((int)std::min<uint64_t>((*W->Processed)*100/W->Total,100));
  return N;
}

bool OpenZip(const std::string &ArchivePath,ZipReader &Reader,mz_zip_archive &Zip,
             Ps5ArchiveResult &Result)
{
  memset(&Zip,0,sizeof(Zip));
  Reader.Fd=open(ArchivePath.c_str(),O_RDONLY);
  if (Reader.Fd<0)
  {
    Result.SetError(PS5E_READ,std::string("cannot open archive file: ")+strerror(errno));
    return false;
  }
  struct stat St;
  if (fstat(Reader.Fd,&St)!=0)
  {
    Result.SetError(PS5E_READ,"cannot stat archive file");
    return false;
  }
  Reader.Size=(uint64_t)St.st_size;
  Zip.m_pRead=ZipReadFunc;
  Zip.m_pIO_opaque=&Reader;
  if (!mz_zip_reader_init(&Zip,Reader.Size,0))
  {
    mz_zip_error E=mz_zip_get_last_error(&Zip);
    if (E==MZ_ZIP_UNSUPPORTED_MULTIDISK)
      Result.SetError(PS5E_UNKNOWN_FORMAT,"split/multi-disk ZIP is not supported");
    else if (E==MZ_ZIP_ALLOC_FAILED)
      Result.SetError(PS5E_NO_MEMORY,"out of memory");
    else if (Reader.ReadErrno!=0)
      Result.SetError(PS5E_READ,std::string("read error: ")+strerror(Reader.ReadErrno));
    else
      Result.SetError(PS5E_BAD_ARCHIVE,std::string("not a ZIP archive or broken central directory (")+
                      mz_zip_get_error_string(E)+")");
    return false;
  }
  return true;
}

std::string ZipEntryName(mz_zip_archive &Zip,mz_uint Index)
{
  char Name[4096];
  mz_uint Len=mz_zip_reader_get_filename(&Zip,Index,Name,sizeof(Name));
  if (Len==0)
    return std::string();
  return std::string(Name);
}

} // namespace

bool GetZipInfo(const std::string &ArchivePath,Ps5ArchiveInfo &Info)
{
  Info=Ps5ArchiveInfo();
  ZipReader Reader;
  mz_zip_archive Zip;
  if (!OpenZip(ArchivePath,Reader,Zip,Info.open))
    return false;

  mz_uint Num=mz_zip_reader_get_num_files(&Zip);
  std::set<std::string> Seen;
  for (mz_uint I=0;I<Num;I++)
  {
    mz_zip_archive_file_stat Stat;
    if (!mz_zip_reader_file_stat(&Zip,I,&Stat))
      continue;
    if (Stat.m_is_directory)
      continue;
    std::string Member;
    bool IsDir=false;
    if (NormalizeZipMember(ZipEntryName(Zip,I),Member,IsDir))
    {
      if (IsDir)
        continue;
      Ps5NoteMemberName(Seen,Info,Member);
    }
    Info.unpacked_bytes=Ps5SatAdd(Info.unpacked_bytes,Stat.m_uncomp_size);
    Info.files++;
    std::string Lower=ZipEntryName(Zip,I);
    for (size_t C=0;C<Lower.size();C++)
      Lower[C]=Lower[C]=='\\' ? '/':(char)std::tolower((unsigned char)Lower[C]);
    if (Lower=="sce_sys/param.json" ||
        (Lower.size()>19 && Lower.compare(Lower.size()-19,19,"/sce_sys/param.json")==0))
      Info.has_param_json=true;
  }
  Info.known=true;
  Info.open.SetSuccess();
  mz_zip_reader_end(&Zip);
  return true;
}

Ps5ArchiveResult RunZipExtract(const std::string &ArchivePath,const std::string &DestPath,bool TestOnly)
{
  Ps5ArchiveResult Result;
  Result.SetError(PS5E_UNKNOWN,"zip extraction error");
  Ps5LastWriteErrno=0;

  ZipReader Reader;
  mz_zip_archive Zip;
  if (!OpenZip(ArchivePath,Reader,Zip,Result))
    return Result;

  mz_uint Num=mz_zip_reader_get_num_files(&Zip);
  uint64_t Total=0;
  for (mz_uint I=0;I<Num;I++)
  {
    mz_zip_archive_file_stat Stat;
    if (mz_zip_reader_file_stat(&Zip,I,&Stat) && !Stat.m_is_directory)
      Total=Ps5SatAdd(Total,Stat.m_uncomp_size);
  }

  uint64_t Processed=0;
  bool Failed=false;
  for (mz_uint I=0;I<Num && !Failed;I++)
  {
    Failed=true; // Cleared at the end of a successful iteration.
    mz_zip_archive_file_stat Stat;
    std::string RawName=ZipEntryName(Zip,I);
    if (!mz_zip_reader_file_stat(&Zip,I,&Stat))
    {
      Result.SetError(PS5E_BAD_ARCHIVE,"broken ZIP central directory entry");
      Result.failed_file=RawName;
      break;
    }

    std::string Member;
    bool IsDir=false;
    if (!NormalizeZipMember(RawName,Member,IsDir))
    {
      Result.SetError(PS5E_BAD_ARCHIVE,"unsafe or empty path in ZIP");
      Result.failed_file=RawName;
      break;
    }
    IsDir=IsDir || Stat.m_is_directory;

    if (IsDir)
    {
      if (!TestOnly && !MkdirAllZ(JoinPathZ(DestPath,Member)))
      {
        Result.SetError(errno==ENOSPC ? PS5E_NO_SPACE:PS5E_CREATE,
                        std::string("cannot create directory: ")+strerror(errno));
        Result.failed_file=Member;
        break;
      }
      Failed=false;
      continue;
    }

    if (!TestOnly && Ps5ResumeActive() && Ps5ResumeShouldSkip(Member))
    {
      // Already extracted and verified in an interrupted earlier run.
      Failed=false;
      continue;
    }
    Ps5StatusCurrentFile(Member);

    if (Stat.m_is_encrypted)
    {
      Result.SetError(PS5E_UNKNOWN_FORMAT,"encrypted ZIP entries are not supported (extract on a PC)");
      Result.encrypted=true;
      Result.failed_file=Member;
      break;
    }
    if (!Stat.m_is_supported)
    {
      Result.SetError(PS5E_UNKNOWN_FORMAT,"unsupported ZIP compression method (only Store and Deflate)");
      Result.failed_file=Member;
      break;
    }

    ZipWriter Writer;
    Writer.Fd=-1;
    Writer.WriteErrno=0;
    Writer.Processed=&Processed;
    Writer.Total=Total;

    if (!TestOnly)
    {
      std::string FullPath=JoinPathZ(DestPath,Member);
      if (!MkdirAllZ(DirNameZ(FullPath)))
      {
        Result.SetError(errno==ENOSPC ? PS5E_NO_SPACE:PS5E_CREATE,
                        std::string("cannot create directory: ")+strerror(errno));
        Result.failed_file=Member;
        break;
      }
      Writer.Fd=open(FullPath.c_str(),O_WRONLY|O_CREAT|O_TRUNC,0666);
      if (Writer.Fd<0)
      {
        Result.SetError(errno==ENOSPC ? PS5E_NO_SPACE:PS5E_CREATE,
                        std::string("cannot create output file: ")+strerror(errno));
        Result.failed_file=Member;
        break;
      }
    }

    Reader.ReadErrno=0;
    mz_bool Ok=mz_zip_reader_extract_to_callback(&Zip,I,ZipWriteFunc,&Writer,0);
    int CloseRes=0;
    bool Synced=false;
    if (Writer.Fd>=0)
    {
      if (Ok && Writer.WriteErrno==0 && Ps5ResumeActive())
      {
        Synced=fsync(Writer.Fd)==0;
        if (!Synced)
          Ps5ResumeSyncFailed(Member,errno);
      }
      CloseRes=close(Writer.Fd);
      if (CloseRes!=0 && Writer.WriteErrno==0)
        Writer.WriteErrno=errno;
    }

    if (!Ok || Writer.WriteErrno!=0)
    {
      mz_zip_error E=mz_zip_get_last_error(&Zip);
      Result.failed_file=Member;
      if (Writer.WriteErrno==ENOSPC)
        Result.SetError(PS5E_NO_SPACE,"no space left on device");
      else if (Writer.WriteErrno!=0)
        Result.SetError(PS5E_WRITE,std::string("write error: ")+strerror(Writer.WriteErrno));
      else if (E==MZ_ZIP_CRC_CHECK_FAILED)
        Result.SetError(PS5E_BAD_DATA,"CRC error (corrupt data)");
      else if (E==MZ_ZIP_DECOMPRESSION_FAILED || E==MZ_ZIP_UNEXPECTED_DECOMPRESSED_SIZE)
        Result.SetError(PS5E_BAD_DATA,"data error (corrupt data)");
      else if (E==MZ_ZIP_ALLOC_FAILED)
        Result.SetError(PS5E_NO_MEMORY,"out of memory");
      else if (Reader.ReadErrno!=0)
        Result.SetError(PS5E_READ,std::string("read error: ")+strerror(Reader.ReadErrno));
      else if (E==MZ_ZIP_FILE_READ_FAILED || E==MZ_ZIP_INVALID_HEADER_OR_CORRUPTED)
        Result.SetError(PS5E_BAD_ARCHIVE,"truncated archive or broken local header");
      else
        Result.SetError(PS5E_UNKNOWN,std::string("zip error: ")+mz_zip_get_error_string(E));
      break;
    }
    if (Synced && CloseRes==0)
      Ps5ResumeFileDone(Member,JoinPathZ(DestPath,Member),Stat.m_uncomp_size,Stat.m_crc32,true);
    Failed=false;
  }

  if (!Failed)
  {
    if (Num==0)
      Result.SetError(PS5E_NO_FILES,"ZIP archive is empty");
    else
      Result.SetSuccess();
  }

  Result.processed_bytes=Processed;
  mz_zip_reader_end(&Zip);
  return Result;
}

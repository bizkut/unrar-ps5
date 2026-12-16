#include "ps5_7z.hpp"

#include "../lzma2601/CPP/Common/MyInitGuid.h"
#include "../lzma2601/CPP/Common/MyCom.h"
#include "../lzma2601/CPP/Windows/PropVariant.h"
#include "../lzma2601/CPP/7zip/Archive/7z/7zHandler.h"
#include "../lzma2601/CPP/7zip/Archive/IArchive.h"
#include "../lzma2601/CPP/7zip/IPassword.h"
#include "../lzma2601/CPP/7zip/IStream.h"

#include <algorithm>
#include <cerrno>
#include <cctype>
#include <climits>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <set>
#include <string>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include <vector>

extern "C" void Ps5UnrarProgress(int Percent);

using namespace NArchive;
using namespace NWindows;

static std::string DirName7z(const std::string &Path)
{
  size_t Pos=Path.find_last_of('/');
  if (Pos==std::string::npos)
    return ".";
  if (Pos==0)
    return "/";
  return Path.substr(0,Pos);
}

static std::string BaseName7z(const std::string &Path)
{
  size_t Pos=Path.find_last_of('/');
  return Pos==std::string::npos ? Path:Path.substr(Pos+1);
}

static std::string ToLowerAscii7z(const std::string &Value)
{
  std::string Lower=Value;
  for (size_t I=0;I<Lower.size();I++)
    Lower[I]=(char)std::tolower((unsigned char)Lower[I]);
  return Lower;
}

static std::string JoinPath7z(const std::string &Left,const std::string &Right)
{
  if (Left.empty() || Right.empty() || Right[0]=='/')
    return Left.empty() ? Right:Left;
  if (Left[Left.size()-1]=='/')
    return Left+Right;
  return Left+"/"+Right;
}

static bool MkdirAll7z(const std::string &Path)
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

// Decodes UTF-8 (config file encoding) to UString. Invalid bytes are taken
// as Latin-1 so plain 8-bit input still round-trips. Code points above the
// BMP are stored as UTF-16 surrogate pairs, which is what 7-Zip feeds into
// the AES key derivation (UTF-16LE password bytes).
static UString Utf8ToUString(const std::string &Value)
{
  UString Out;
  size_t I=0;
  while (I<Value.size())
  {
    unsigned char C=(unsigned char)Value[I];
    unsigned Cp=C;
    size_t Len=1;
    if (C>=0xc2 && C<=0xdf && I+1<Value.size() && (Value[I+1]&0xc0)==0x80)
    {
      Cp=((C&0x1f)<<6)|(Value[I+1]&0x3f);
      Len=2;
    }
    else if (C>=0xe0 && C<=0xef && I+2<Value.size() && (Value[I+1]&0xc0)==0x80 && (Value[I+2]&0xc0)==0x80)
    {
      Cp=((C&0x0f)<<12)|((Value[I+1]&0x3f)<<6)|(Value[I+2]&0x3f);
      Len=3;
      if (Cp<0x800 || (Cp>=0xd800 && Cp<=0xdfff))
      {
        Cp=C;
        Len=1;
      }
    }
    else if (C>=0xf0 && C<=0xf4 && I+3<Value.size() && (Value[I+1]&0xc0)==0x80 &&
             (Value[I+2]&0xc0)==0x80 && (Value[I+3]&0xc0)==0x80)
    {
      Cp=((C&0x07)<<18)|((Value[I+1]&0x3f)<<12)|((Value[I+2]&0x3f)<<6)|(Value[I+3]&0x3f);
      Len=4;
      if (Cp<0x10000 || Cp>0x10ffff)
      {
        Cp=C;
        Len=1;
      }
    }
    if (Cp>=0x10000)
    {
      Cp-=0x10000;
      Out+=(wchar_t)(0xd800+(Cp>>10));
      Out+=(wchar_t)(0xdc00+(Cp&0x3ff));
    }
    else
      Out+=(wchar_t)Cp;
    I+=Len;
  }
  return Out;
}

static std::string WideToUtf8(const wchar_t *Value,unsigned Len)
{
  std::string Out;
  for (unsigned I=0;I<Len;I++)
  {
    unsigned C=(unsigned)Value[I];
    if (C<0x80)
      Out+=(char)C;
    else if (C<0x800)
    {
      Out+=(char)(0xc0 | (C>>6));
      Out+=(char)(0x80 | (C&0x3f));
    }
    else if (C<0x10000)
    {
      Out+=(char)(0xe0 | (C>>12));
      Out+=(char)(0x80 | ((C>>6)&0x3f));
      Out+=(char)(0x80 | (C&0x3f));
    }
    else
    {
      Out+=(char)(0xf0 | (C>>18));
      Out+=(char)(0x80 | ((C>>12)&0x3f));
      Out+=(char)(0x80 | ((C>>6)&0x3f));
      Out+=(char)(0x80 | (C&0x3f));
    }
  }
  return Out;
}

static std::string BstrToUtf8(BSTR Value)
{
  if (!Value)
    return std::string();
  return WideToUtf8(Value,::SysStringLen(Value));
}

static bool IsSafeMemberPath(const std::string &Path)
{
  if (Path.empty() || Path[0]=='/' || Path[0]=='\\')
    return false;
  if (Path.size()>=2 && std::isalpha((unsigned char)Path[0]) && Path[1]==':')
    return false;

  size_t Pos=0;
  while (Pos<=Path.size())
  {
    size_t Next=Path.find_first_of("/\\",Pos);
    std::string Part=Path.substr(Pos,Next==std::string::npos ? std::string::npos:Next-Pos);
    if (Part==".." || Part.empty())
      return false;
    if (Next==std::string::npos)
      break;
    Pos=Next+1;
  }
  return true;
}

static std::string NormalizeMemberPath(const std::string &Path)
{
  std::string Out=Path;
  for (size_t I=0;I<Out.size();I++)
    if (Out[I]=='\\')
      Out[I]='/';
  return Out;
}

static HRESULT ErrnoToHresult()
{
  if (errno==ENOMEM)
    return E_OUTOFMEMORY;
  return E_FAIL;
}

class CPosixInStream Z7_final:
  public IInStream,
  public IStreamGetSize,
  public CMyUnknownImp
{
  Z7_COM_UNKNOWN_IMP_3(IInStream,ISequentialInStream,IStreamGetSize)
  Z7_IFACE_COM7_IMP(ISequentialInStream)
  Z7_IFACE_COM7_IMP(IInStream)
  Z7_IFACE_COM7_IMP(IStreamGetSize)

  int Fd;
  UInt64 Size;

public:
  CPosixInStream():Fd(-1),Size(0) {}
  ~CPosixInStream()
  {
    if (Fd>=0)
      close(Fd);
  }

  bool Open(const std::string &Path)
  {
    Fd=open(Path.c_str(),O_RDONLY);
    if (Fd<0)
      return false;
    struct stat St;
    if (fstat(Fd,&St)!=0)
      return false;
    Size=(UInt64)St.st_size;
    return true;
  }
};

Z7_COM7F_IMF(CPosixInStream::Read(void *Data,UInt32 SizeToRead,UInt32 *ProcessedSize))
{
  if (ProcessedSize)
    *ProcessedSize=0;
  if (SizeToRead==0)
    return S_OK;
  ssize_t ReadSize=read(Fd,Data,SizeToRead);
  if (ReadSize<0)
    return ErrnoToHresult();
  if (ProcessedSize)
    *ProcessedSize=(UInt32)ReadSize;
  return S_OK;
}

Z7_COM7F_IMF(CPosixInStream::Seek(Int64 Offset,UInt32 SeekOrigin,UInt64 *NewPosition))
{
  int Whence=SEEK_SET;
  if (SeekOrigin==STREAM_SEEK_CUR)
    Whence=SEEK_CUR;
  else if (SeekOrigin==STREAM_SEEK_END)
    Whence=SEEK_END;
  else if (SeekOrigin!=STREAM_SEEK_SET)
    return STG_E_INVALIDFUNCTION;

  off_t Pos=lseek(Fd,(off_t)Offset,Whence);
  if (Pos<0)
    return ErrnoToHresult();
  if (NewPosition)
    *NewPosition=(UInt64)Pos;
  return S_OK;
}

Z7_COM7F_IMF(CPosixInStream::GetSize(UInt64 *OutSize))
{
  *OutSize=Size;
  return S_OK;
}

struct CVolumeInfo
{
  std::string path;
  UInt64 size;
  UInt64 start;
};

class CVolumeInStream Z7_final:
  public IInStream,
  public IStreamGetSize,
  public CMyUnknownImp
{
  Z7_COM_UNKNOWN_IMP_3(IInStream,ISequentialInStream,IStreamGetSize)
  Z7_IFACE_COM7_IMP(ISequentialInStream)
  Z7_IFACE_COM7_IMP(IInStream)
  Z7_IFACE_COM7_IMP(IStreamGetSize)

  std::vector<CVolumeInfo> Volumes;
  UInt64 Pos;
  UInt64 TotalSize;
  int CurrentFd;
  size_t CurrentIndex;

  bool OpenVolume(size_t Index)
  {
    if (CurrentIndex==Index && CurrentFd>=0)
      return true;
    if (CurrentFd>=0)
      close(CurrentFd);
    CurrentFd=open(Volumes[Index].path.c_str(),O_RDONLY);
    CurrentIndex=Index;
    return CurrentFd>=0;
  }

public:
  std::string MissingVolume;

  CVolumeInStream():Pos(0),TotalSize(0),CurrentFd(-1),CurrentIndex((size_t)-1) {}
  ~CVolumeInStream()
  {
    if (CurrentFd>=0)
      close(CurrentFd);
  }

  bool Open(const std::string &ArchivePath)
  {
    std::string Name=BaseName7z(ArchivePath);
    if (Name.size()<3)
      return false;
    std::string Prefix=JoinPath7z(DirName7z(ArchivePath),Name.substr(0,Name.size()-3));

    for (unsigned Part=1;Part<=999;Part++)
    {
      char Suffix[4];
      snprintf(Suffix,sizeof(Suffix),"%03u",Part);
      std::string Path=Prefix+Suffix;
      struct stat St;
      if (stat(Path.c_str(),&St)!=0)
      {
        if (Part==1)
          return false;
        break;
      }
      if (!S_ISREG(St.st_mode))
        break;
      CVolumeInfo Info;
      Info.path=Path;
      Info.size=(UInt64)St.st_size;
      Info.start=TotalSize;
      TotalSize+=Info.size;
      Volumes.push_back(Info);
    }
    if (!Volumes.empty())
    {
      for (unsigned Part=(unsigned)Volumes.size()+2;Part<=999;Part++)
      {
        char Suffix[4];
        snprintf(Suffix,sizeof(Suffix),"%03u",Part);
        std::string Path=Prefix+Suffix;
        struct stat St;
        if (stat(Path.c_str(),&St)==0)
        {
          char MissingSuffix[4];
          snprintf(MissingSuffix,sizeof(MissingSuffix),"%03u",(unsigned)Volumes.size()+1);
          MissingVolume=Prefix+MissingSuffix;
          break;
        }
      }
    }
    return !Volumes.empty();
  }

  const std::vector<CVolumeInfo> &GetVolumes() const { return Volumes; }
};

Z7_COM7F_IMF(CVolumeInStream::Read(void *Data,UInt32 SizeToRead,UInt32 *ProcessedSize))
{
  if (ProcessedSize)
    *ProcessedSize=0;
  if (SizeToRead==0)
    return S_OK;
  if (Pos>=TotalSize)
  {
    return S_OK;
  }

  UInt32 Done=0;
  while (Done<SizeToRead && Pos<TotalSize)
  {
    size_t Index=0;
    while (Index+1<Volumes.size() && Pos>=Volumes[Index].start+Volumes[Index].size)
      Index++;
    if (!OpenVolume(Index))
      return ErrnoToHresult();
    UInt64 LocalPos=Pos-Volumes[Index].start;
    if (lseek(CurrentFd,(off_t)LocalPos,SEEK_SET)<0)
      return ErrnoToHresult();
    UInt64 Avail=Volumes[Index].size-LocalPos;
    UInt32 Cur=(UInt32)std::min<UInt64>(Avail,SizeToRead-Done);
    ssize_t ReadSize=read(CurrentFd,(Byte *)Data+Done,Cur);
    if (ReadSize<0)
      return ErrnoToHresult();
    if (ReadSize==0)
      break;
    Done+=(UInt32)ReadSize;
    Pos+=(UInt32)ReadSize;
  }
  if (ProcessedSize)
    *ProcessedSize=Done;
  return S_OK;
}

Z7_COM7F_IMF(CVolumeInStream::Seek(Int64 Offset,UInt32 SeekOrigin,UInt64 *NewPosition))
{
  UInt64 Base=0;
  if (SeekOrigin==STREAM_SEEK_SET)
    Base=0;
  else if (SeekOrigin==STREAM_SEEK_CUR)
    Base=Pos;
  else if (SeekOrigin==STREAM_SEEK_END)
    Base=TotalSize;
  else
    return STG_E_INVALIDFUNCTION;

  if (Offset<0 && Base<(UInt64)(-Offset))
    return HRESULT_WIN32_ERROR_NEGATIVE_SEEK;
  Pos=Offset<0 ? Base-(UInt64)(-Offset):Base+(UInt64)Offset;
  if (NewPosition)
    *NewPosition=Pos;
  return S_OK;
}

Z7_COM7F_IMF(CVolumeInStream::GetSize(UInt64 *OutSize))
{
  *OutSize=TotalSize;
  return S_OK;
}

class CPosixOutStream Z7_final:
  public ISequentialOutStream,
  public CMyUnknownImp
{
  Z7_COM_UNKNOWN_IMP_1(ISequentialOutStream)
  Z7_IFACE_COM7_IMP(ISequentialOutStream)

  int Fd;

public:
  CPosixOutStream():Fd(-1) {}
  ~CPosixOutStream()
  {
    if (Fd>=0)
      close(Fd);
  }

  bool Create(const std::string &Path)
  {
    Fd=open(Path.c_str(),O_WRONLY|O_CREAT|O_TRUNC,0666);
    return Fd>=0;
  }

  // Optionally flushes data to disk (for the resume journal) and closes the
  // file. Returns false if close() failed (data may be lost: write error).
  // SyncErrno is set when the fsync failed (file is then not journaled).
  bool Finish(bool Sync,int &SyncErrno,int &CloseErrno)
  {
    SyncErrno=0;
    CloseErrno=0;
    if (Fd<0)
      return true;
    if (Sync && fsync(Fd)!=0)
      SyncErrno=errno;
    int Res=close(Fd);
    if (Res!=0)
      CloseErrno=errno;
    Fd=-1;
    return Res==0;
  }
};

Z7_COM7F_IMF(CPosixOutStream::Write(const void *Data,UInt32 SizeToWrite,UInt32 *ProcessedSize))
{
  if (ProcessedSize)
    *ProcessedSize=0;
  if (SizeToWrite==0)
    return S_OK;
  ssize_t Written=write(Fd,Data,SizeToWrite);
  if (Written<0)
  {
    Ps5LastWriteErrno=errno;
    return ErrnoToHresult();
  }
  if (ProcessedSize)
    *ProcessedSize=(UInt32)Written;
  return S_OK;
}

class COpenCallback Z7_final:
  public IArchiveOpenCallback,
  public IArchiveOpenVolumeCallback,
  public ICryptoGetTextPassword,
  public CMyUnknownImp
{
  Z7_COM_UNKNOWN_IMP_3(IArchiveOpenCallback,IArchiveOpenVolumeCallback,ICryptoGetTextPassword)
  Z7_IFACE_COM7_IMP(IArchiveOpenCallback)
  Z7_IFACE_COM7_IMP(IArchiveOpenVolumeCallback)
  Z7_IFACE_COM7_IMP(ICryptoGetTextPassword)

  std::string Folder;
  std::string Name;
  UString Password;
  bool PasswordDefined;

public:
  COpenCallback(const std::string &ArchivePath,const std::string &PasswordUtf8):
    Folder(DirName7z(ArchivePath)),Name(BaseName7z(ArchivePath)),
    Password(Utf8ToUString(PasswordUtf8)),PasswordDefined(!PasswordUtf8.empty()),
    PasswordRequested(false) {}

  std::string MissingVolume;
  bool PasswordRequested;
};

Z7_COM7F_IMF(COpenCallback::SetTotal(const UInt64 *,const UInt64 *))
{
  return S_OK;
}

Z7_COM7F_IMF(COpenCallback::SetCompleted(const UInt64 *,const UInt64 *))
{
  return S_OK;
}

Z7_COM7F_IMF(COpenCallback::GetProperty(PROPID PropID,PROPVARIANT *Value))
{
  NCOM::CPropVariant Prop;
  if (PropID==kpidName)
    Prop=Utf8ToUString(Name);
  Prop.Detach(Value);
  return S_OK;
}

Z7_COM7F_IMF(COpenCallback::GetStream(const wchar_t *NameW,IInStream **InStream))
{
  *InStream=NULL;
  std::string Requested=WideToUtf8(NameW,(unsigned)wcslen(NameW));
  Requested=BaseName7z(Requested);
  if (!IsSafeMemberPath(Requested))
    return S_FALSE;

  std::string Path=JoinPath7z(Folder,Requested);
  CPosixInStream *StreamSpec=new CPosixInStream;
  CMyComPtr<IInStream> Stream=StreamSpec;
  if (!StreamSpec->Open(Path))
  {
    MissingVolume=Path;
    return S_FALSE;
  }
  *InStream=Stream.Detach();
  return S_OK;
}

Z7_COM7F_IMF(COpenCallback::CryptoGetTextPassword(BSTR *OutPassword))
{
  PasswordRequested=true;
  if (!PasswordDefined)
    return E_ABORT;
  return StringToBstr(Password,OutPassword);
}

class CExtractCallback Z7_final:
  public IArchiveExtractCallback,
  public IArchiveExtractCallbackMessage2,
  public ICryptoGetTextPassword,
  public CMyUnknownImp
{
  Z7_COM_UNKNOWN_IMP_3(IArchiveExtractCallback,IArchiveExtractCallbackMessage2,ICryptoGetTextPassword)
  Z7_IFACE_COM7_IMP(IProgress)
  Z7_IFACE_COM7_IMP(IArchiveExtractCallback)
  Z7_IFACE_COM7_IMP(IArchiveExtractCallbackMessage2)
  Z7_IFACE_COM7_IMP(ICryptoGetTextPassword)

  CMyComPtr<IInArchive> Archive;
  std::string DestPath;
  UString Password;
  bool PasswordDefined;
  UInt64 Total;
  int LastOpResult;

public:
  CExtractCallback(IInArchive *ArchiveHandler,const std::string &Dest,
                   const std::string &PasswordUtf8,bool Test):
    Archive(ArchiveHandler),DestPath(Dest),Password(Utf8ToUString(PasswordUtf8)),
    PasswordDefined(!PasswordUtf8.empty()),Total(0),LastOpResult(NExtract::NOperationResult::kOK),
    TestMode(Test),CurrentIndex((UInt32)(Int32)-1),FailedIndex((UInt32)(Int32)-1),
    PasswordRequested(false),Completed(0),CreateFailed(false),CreateErrno(0),UnsafePath(false),
    CurOutSpec(NULL),CurSize(0),CurCrc(0),CurHasCrc(false) {}

  int GetLastOpResult() const { return LastOpResult; }

  bool TestMode;
  UInt32 CurrentIndex;
  UInt32 FailedIndex;
  bool PasswordRequested;
  UInt64 Completed;
  bool CreateFailed;
  int CreateErrno;
  bool UnsafePath;
  std::string CreateFailedPath;

  // Current output file, kept alive until SetOperationResult so it can be
  // fsynced and journaled for resume.
  CMyComPtr<ISequentialOutStream> CurOut;
  CPosixOutStream *CurOutSpec;
  std::string CurMember;
  std::string CurFullPath;
  UInt64 CurSize;
  UInt32 CurCrc;
  bool CurHasCrc;
};

Z7_COM7F_IMF(CExtractCallback::SetTotal(UInt64 TotalValue))
{
  Total=TotalValue;
  return S_OK;
}

Z7_COM7F_IMF(CExtractCallback::SetCompleted(const UInt64 *CompleteValue))
{
  if (CompleteValue)
  {
    Completed=*CompleteValue;
    Ps5StatusSetEngineBytes(Completed);
  }
  if (CompleteValue && Total>0)
  {
    UInt64 Percent=(*CompleteValue)*100/Total;
    Ps5UnrarProgress((int)std::min<UInt64>(Percent,100));
  }
  return S_OK;
}

Z7_COM7F_IMF(CExtractCallback::GetStream(UInt32 Index,ISequentialOutStream **OutStream,
                                         Int32 AskExtractMode))
{
  *OutStream=NULL;
  CurrentIndex=Index;
  CurOut.Release();
  CurOutSpec=NULL;
  CurMember.clear();
  if (AskExtractMode==NExtract::NAskMode::kSkip)
    return S_OK;

  NCOM::CPropVariant Prop;
  RINOK(Archive->GetProperty(Index,kpidPath,&Prop))

  std::string Member;
  if (Prop.vt==VT_EMPTY)
    Member="empty";
  else if (Prop.vt==VT_BSTR)
    Member=BstrToUtf8(Prop.bstrVal);
  else
    return E_FAIL;

  Member=NormalizeMemberPath(Member);
  Ps5StatusCurrentFile(Member);
  if (AskExtractMode!=NExtract::NAskMode::kExtract || TestMode)
    return S_OK;
  if (!IsSafeMemberPath(Member))
  {
    UnsafePath=true;
    CreateFailedPath=Member;
    return E_FAIL;
  }

  bool IsDir=false;
  NCOM::CPropVariant IsDirProp;
  RINOK(Archive->GetProperty(Index,kpidIsDir,&IsDirProp))
  if (IsDirProp.vt==VT_BOOL)
    IsDir=IsDirProp.boolVal!=VARIANT_FALSE;

  std::string FullPath=JoinPath7z(DestPath,Member);
  if (IsDir)
  {
    if (MkdirAll7z(FullPath))
      return S_OK;
    CreateFailed=true;
    CreateErrno=errno;
    CreateFailedPath=Member;
    return E_FAIL;
  }

  std::string Parent=DirName7z(FullPath);
  if (!MkdirAll7z(Parent))
  {
    CreateFailed=true;
    CreateErrno=errno;
    CreateFailedPath=Member;
    return E_FAIL;
  }

  CPosixOutStream *StreamSpec=new CPosixOutStream;
  CMyComPtr<ISequentialOutStream> Stream=StreamSpec;
  if (!StreamSpec->Create(FullPath))
  {
    CreateFailed=true;
    CreateErrno=errno;
    CreateFailedPath=Member;
    return ErrnoToHresult();
  }

  CurOut=Stream;
  CurOutSpec=StreamSpec;
  CurMember=Member;
  CurFullPath=FullPath;
  CurSize=0;
  CurCrc=0;
  CurHasCrc=false;
  {
    NCOM::CPropVariant SizeProp;
    if (Archive->GetProperty(Index,kpidSize,&SizeProp)==S_OK && SizeProp.vt==VT_UI8)
      CurSize=SizeProp.uhVal.QuadPart;
    NCOM::CPropVariant CrcProp;
    if (Archive->GetProperty(Index,kpidCRC,&CrcProp)==S_OK && CrcProp.vt==VT_UI4)
    {
      CurCrc=CrcProp.ulVal;
      CurHasCrc=true;
    }
  }
  *OutStream=Stream.Detach();
  return S_OK;
}

Z7_COM7F_IMF(CExtractCallback::PrepareOperation(Int32))
{
  return S_OK;
}

Z7_COM7F_IMF(CExtractCallback::SetOperationResult(Int32 OpRes))
{
  if (CurOutSpec!=NULL)
  {
    bool Journal=OpRes==NExtract::NOperationResult::kOK && !CurMember.empty() && Ps5ResumeActive();
    int SyncErrno=0,CloseErrno=0;
    bool Closed=CurOutSpec->Finish(Journal,SyncErrno,CloseErrno);
    if (!Closed && OpRes==NExtract::NOperationResult::kOK)
    {
      // Delayed write error reported by close(): the file is incomplete.
      Ps5LastWriteErrno=CloseErrno;
      FailedIndex=CurrentIndex;
      CurOut.Release();
      CurOutSpec=NULL;
      CurMember.clear();
      return E_FAIL;
    }
    if (Journal && SyncErrno!=0)
      Ps5ResumeSyncFailed(CurMember,SyncErrno);
    else if (Journal)
      Ps5ResumeFileDone(CurMember,CurFullPath,CurSize,CurCrc,CurHasCrc);
  }
  CurOut.Release();
  CurOutSpec=NULL;
  CurMember.clear();
  if (OpRes!=NExtract::NOperationResult::kOK)
  {
    if (LastOpResult==NExtract::NOperationResult::kOK)
      FailedIndex=CurrentIndex;
    LastOpResult=OpRes;
  }
  return S_OK;
}

Z7_COM7F_IMF(CExtractCallback::ReportExtractResult(UInt32 IndexType,UInt32 Index,Int32 OpRes))
{
  if (OpRes!=NExtract::NOperationResult::kOK)
  {
    if (LastOpResult==NExtract::NOperationResult::kOK && IndexType==NEventIndexType::kInArcIndex)
      FailedIndex=Index;
    LastOpResult=OpRes;
  }
  return S_OK;
}

Z7_COM7F_IMF(CExtractCallback::CryptoGetTextPassword(BSTR *OutPassword))
{
  PasswordRequested=true;
  if (!PasswordDefined)
    return E_ABORT;
  return StringToBstr(Password,OutPassword);
}

static void Set7zProperties(IInArchive *Archive,uint Threads)
{
  CMyComPtr<ISetProperties> SetProperties;
  Archive->QueryInterface(IID_ISetProperties,(void **)&SetProperties);
  if (!SetProperties)
    return;

  if (Threads>0)
  {
    UInt32 Clamped=std::min<uint>(std::max<uint>(Threads,1),8);
    const wchar_t *Names[2]={ L"mt", L"mtf" };
    NCOM::CPropVariant Values[2];
    Values[0]=(UInt32)Clamped;
    Values[1]=true;
    SetProperties->SetProperties(Names,Values,2);
  }
}

static std::string ItemPath7z(IInArchive *Archive,UInt32 Index)
{
  if (Index==(UInt32)(Int32)-1)
    return std::string();
  NCOM::CPropVariant Prop;
  if (Archive->GetProperty(Index,kpidPath,&Prop)!=S_OK || Prop.vt!=VT_BSTR)
    return std::string();
  return NormalizeMemberPath(BstrToUtf8(Prop.bstrVal));
}

static bool ItemEncrypted7z(IInArchive *Archive,UInt32 Index)
{
  if (Index==(UInt32)(Int32)-1)
    return false;
  NCOM::CPropVariant Prop;
  if (Archive->GetProperty(Index,kpidEncrypted,&Prop)!=S_OK || Prop.vt!=VT_BOOL)
    return false;
  return Prop.boolVal!=VARIANT_FALSE;
}

static bool AnyItemEncrypted7z(IInArchive *Archive)
{
  UInt32 Num=0;
  if (Archive->GetNumberOfItems(&Num)!=S_OK)
    return false;
  for (UInt32 I=0;I<Num;I++)
    if (ItemEncrypted7z(Archive,I))
      return true;
  return false;
}

// Opens a 7z archive (single file or .7z.001 multipart). On failure fills
// Result with a classified error.
static bool Open7z(const std::string &ArchivePath,const std::string &Password,uint Threads,
                   CMyComPtr<IInArchive> &Archive,Ps5ArchiveResult &Result)
{
  Archive=new NArchive::N7z::CHandler;
  Set7zProperties(Archive,Threads);

  CMyComPtr<IInStream> InStream;
  CVolumeInStream *VolumeStreamSpec=NULL;
  std::string LowerArchivePath=ToLowerAscii7z(ArchivePath);
  if (LowerArchivePath.size()>7 && LowerArchivePath.substr(LowerArchivePath.size()-7)==".7z.001")
  {
    VolumeStreamSpec=new CVolumeInStream;
    CMyComPtr<IInStream> Temp=VolumeStreamSpec;
    if (!VolumeStreamSpec->Open(ArchivePath))
    {
      Result.SetError(PS5E_MISSING_VOLUME,"cannot open first 7z volume");
      Result.missing_volume=ArchivePath;
      return false;
    }
    if (!VolumeStreamSpec->MissingVolume.empty())
    {
      Result.SetError(PS5E_MISSING_VOLUME,"missing 7z volume");
      Result.missing_volume=VolumeStreamSpec->MissingVolume;
      return false;
    }
    InStream=Temp;
  }
  else
  {
    CPosixInStream *FileStreamSpec=new CPosixInStream;
    CMyComPtr<IInStream> Temp=FileStreamSpec;
    if (!FileStreamSpec->Open(ArchivePath))
    {
      Result.SetError(PS5E_READ,"cannot open archive file");
      return false;
    }
    InStream=Temp;
  }

  COpenCallback *OpenCallbackSpec=new COpenCallback(ArchivePath,Password);
  CMyComPtr<IArchiveOpenCallback> OpenCallback=OpenCallbackSpec;
  UInt64 ScanSize=(UInt64)1<<23;
  HRESULT OpenResult=Archive->Open(InStream,&ScanSize,OpenCallback);
  if (OpenResult!=S_OK)
  {
    if (OpenResult==E_OUTOFMEMORY)
      Result.SetError(PS5E_NO_MEMORY,"out of memory");
    else if (OpenCallbackSpec->PasswordRequested && Password.empty())
      Result.SetError(PS5E_MISSING_PASSWORD,"archive headers are encrypted, set archive_password=");
    else if (OpenCallbackSpec->PasswordRequested)
      Result.SetError(PS5E_BAD_PASSWORD,"wrong password (cannot decrypt 7z headers)");
    else if (!OpenCallbackSpec->MissingVolume.empty())
    {
      Result.SetError(PS5E_MISSING_VOLUME,"missing 7z volume");
      Result.missing_volume=OpenCallbackSpec->MissingVolume;
    }
    else
      Result.SetError(PS5E_BAD_ARCHIVE,"not a 7z archive, truncated or broken headers");
    return false;
  }
  return true;
}

bool Get7zInfo(const std::string &ArchivePath,const std::string &Password,Ps5ArchiveInfo &Info)
{
  Info=Ps5ArchiveInfo();
  CMyComPtr<IInArchive> Archive;
  if (!Open7z(ArchivePath,Password,0,Archive,Info.open))
    return false;

  UInt32 Num=0;
  if (Archive->GetNumberOfItems(&Num)!=S_OK)
  {
    Info.open.SetError(PS5E_BAD_ARCHIVE,"cannot read 7z item list");
    Archive->Close();
    return false;
  }
  std::set<std::string> Seen;
  for (UInt32 I=0;I<Num;I++)
  {
    NCOM::CPropVariant DirProp;
    if (Archive->GetProperty(I,kpidIsDir,&DirProp)==S_OK && DirProp.vt==VT_BOOL &&
        DirProp.boolVal!=VARIANT_FALSE)
      continue;
    NCOM::CPropVariant SizeProp;
    if (Archive->GetProperty(I,kpidSize,&SizeProp)==S_OK && SizeProp.vt==VT_UI8)
      Info.unpacked_bytes=Ps5SatAdd(Info.unpacked_bytes,SizeProp.uhVal.QuadPart);
    else
      Info.size_unknown=true;
    Info.files++;
    Ps5NoteMemberName(Seen,Info,ItemPath7z(Archive,I));
    std::string Path=ToLowerAscii7z(ItemPath7z(Archive,I));
    if (Path=="sce_sys/param.json" ||
        (Path.size()>19 && Path.compare(Path.size()-19,19,"/sce_sys/param.json")==0))
      Info.has_param_json=true;
  }
  Info.known=true;
  Info.open.SetSuccess();
  Archive->Close();
  return true;
}

static void ClassifyOpResult(int OpRes,bool Encrypted,bool PasswordDefined,Ps5ArchiveResult &Result)
{
  switch(OpRes)
  {
    case NExtract::NOperationResult::kUnsupportedMethod:
      Result.SetError(PS5E_UNKNOWN_FORMAT,"unsupported 7z compression method");
      break;
    case NExtract::NOperationResult::kWrongPassword:
      Result.SetError(PS5E_BAD_PASSWORD,"wrong password");
      break;
    case NExtract::NOperationResult::kCRCError:
    case NExtract::NOperationResult::kDataError:
      if (Encrypted && !PasswordDefined)
        Result.SetError(PS5E_MISSING_PASSWORD,"file is encrypted, set archive_password=");
      else if (Encrypted)
        Result.SetError(PS5E_BAD_DATA,OpRes==NExtract::NOperationResult::kCRCError ?
                        "CRC error in encrypted file (wrong password or corrupt data)" :
                        "data error in encrypted file (wrong password or corrupt data)");
      else
        Result.SetError(PS5E_BAD_DATA,OpRes==NExtract::NOperationResult::kCRCError ?
                        "CRC error (corrupt data)":"data error (corrupt data)");
      break;
    case NExtract::NOperationResult::kUnavailable:
      Result.SetError(PS5E_MISSING_VOLUME,"data unavailable (missing volume)");
      break;
    case NExtract::NOperationResult::kUnexpectedEnd:
      Result.SetError(PS5E_BAD_ARCHIVE,"unexpected end of archive (truncated or missing volume)");
      break;
    case NExtract::NOperationResult::kDataAfterEnd:
      Result.SetError(PS5E_BAD_ARCHIVE,"data after end of archive");
      break;
    case NExtract::NOperationResult::kIsNotArc:
      Result.SetError(PS5E_BAD_ARCHIVE,"not a 7z archive");
      break;
    case NExtract::NOperationResult::kHeadersError:
      Result.SetError(PS5E_BAD_ARCHIVE,"7z headers error");
      break;
    default:
      Result.SetError(PS5E_UNKNOWN,"7z extraction error");
      break;
  }
}

Ps5ArchiveResult Run7zExtract(const std::string &ArchivePath,
                              const std::string &DestPath,
                              const std::string &Password,
                              uint Threads,bool TestOnly)
{
  Ps5ArchiveResult Result;
  Result.SetError(PS5E_UNKNOWN,"7z extraction error");
  Ps5LastWriteErrno=0;

  CMyComPtr<IInArchive> Archive;
  if (!Open7z(ArchivePath,Password,Threads,Archive,Result))
    return Result;

  // Resume: only request items that are not already extracted. For solid
  // blocks 7-Zip still decodes the preceding (already done) items in memory
  // and passes them with kSkip, so nothing is written twice.
  std::vector<UInt32> Indices;
  bool Subset=false;
  if (!TestOnly && Ps5ResumeActive())
  {
    UInt32 Num=0;
    Archive->GetNumberOfItems(&Num);
    for (UInt32 I=0;I<Num;I++)
    {
      NCOM::CPropVariant DirProp;
      bool IsDir=Archive->GetProperty(I,kpidIsDir,&DirProp)==S_OK && DirProp.vt==VT_BOOL &&
                 DirProp.boolVal!=VARIANT_FALSE;
      if (!IsDir && Ps5ResumeShouldSkip(ItemPath7z(Archive,I)))
      {
        Subset=true;
        continue;
      }
      Indices.push_back(I);
    }
    if (Subset && Indices.empty())
    {
      Result.SetSuccess();
      Archive->Close();
      return Result;
    }
  }

  CExtractCallback *ExtractCallbackSpec=new CExtractCallback(Archive,DestPath,Password,TestOnly);
  CMyComPtr<IArchiveExtractCallback> ExtractCallback=ExtractCallbackSpec;
  HRESULT ExtractResult=Subset ?
    Archive->Extract(&Indices[0],(UInt32)Indices.size(),0,ExtractCallback) :
    Archive->Extract(NULL,(UInt32)(Int32)-1,TestOnly ? 1:0,ExtractCallback);
  Result.processed_bytes=ExtractCallbackSpec->Completed;

  UInt32 FailedIndex=ExtractCallbackSpec->FailedIndex;
  if (FailedIndex==(UInt32)(Int32)-1 && ExtractResult!=S_OK)
    FailedIndex=ExtractCallbackSpec->CurrentIndex;
  Result.failed_file=ItemPath7z(Archive,FailedIndex);
  Result.encrypted=ItemEncrypted7z(Archive,FailedIndex);

  if (ExtractResult!=S_OK)
  {
    if (ExtractResult==E_OUTOFMEMORY)
      Result.SetError(PS5E_NO_MEMORY,"out of memory");
    else if (ExtractCallbackSpec->UnsafePath)
    {
      Result.SetError(PS5E_BAD_ARCHIVE,"unsafe path in 7z (absolute or ..)");
      Result.failed_file=ExtractCallbackSpec->CreateFailedPath;
    }
    else if (ExtractCallbackSpec->PasswordRequested && Password.empty())
      Result.SetError(PS5E_MISSING_PASSWORD,"file is encrypted, set archive_password=");
    else if (Ps5LastWriteErrno==ENOSPC || ExtractCallbackSpec->CreateErrno==ENOSPC)
      Result.SetError(PS5E_NO_SPACE,"no space left on device");
    else if (ExtractCallbackSpec->CreateFailed)
    {
      Result.SetError(PS5E_CREATE,std::string("cannot create output file: ")+strerror(ExtractCallbackSpec->CreateErrno));
      Result.failed_file=ExtractCallbackSpec->CreateFailedPath;
    }
    else if (Ps5LastWriteErrno!=0)
      Result.SetError(PS5E_WRITE,std::string("write error: ")+strerror(Ps5LastWriteErrno));
    else if (ExtractCallbackSpec->GetLastOpResult()!=NExtract::NOperationResult::kOK)
      ClassifyOpResult(ExtractCallbackSpec->GetLastOpResult(),Result.encrypted || AnyItemEncrypted7z(Archive),
                       !Password.empty(),Result);
    else
      Result.SetError(PS5E_UNKNOWN,"7z extraction error");
    Archive->Close();
    return Result;
  }

  int OpRes=ExtractCallbackSpec->GetLastOpResult();
  if (OpRes!=NExtract::NOperationResult::kOK)
  {
    ClassifyOpResult(OpRes,Result.encrypted,!Password.empty(),Result);
    Archive->Close();
    return Result;
  }

  Result.SetSuccess();
  Result.failed_file.clear();
  Archive->Close();
  return Result;
}

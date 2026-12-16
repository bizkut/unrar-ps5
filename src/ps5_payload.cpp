#include "rar.hpp"
#include "ps5_7z.hpp"
#include "ps5_zip.hpp"
#include "ps5_common.hpp"
#include "ps5_web.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <map>
#include <set>
#include <atomic>
#include <pthread.h>
#include <string>
#ifdef PS5_HOST_TEST
#include "ps5_host_shim.hpp"
#else
#include <sys/cpuset.h>
#endif
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>
#include <vector>

#ifndef UNRAR_DATA_DIR
#define UNRAR_DATA_DIR "/data/unrar"
#endif
#define UNRAR_CONFIG UNRAR_DATA_DIR "/config.ini"
#ifndef DEFAULT_EXTRACT_LOCATION
#define DEFAULT_EXTRACT_LOCATION "/data/homebrew"
#endif
#define STAGING_DIR_NAME ".unrar-staging"

typedef struct notify_request
{
  char unused[45];
  char message[3075];
} notify_request_t;

extern "C" int sceKernelSendNotificationRequest(int, notify_request_t *, size_t, int);

struct PayloadConfig
{
  std::vector<std::string> filenames;
  std::string config_path;
  std::string archive_location;
  std::string archive_password;
  bool delete_after;
  std::string extract_location;
  uint threads;
  int nice;
  uint64 cpu_mask;
  int progress;
  bool test_only;        // test_only=1: verify archive, write nothing.
  bool space_check;      // space_check=0 disables the free-space precheck.
  bool cleanup_on_error; // cleanup_on_error=0 keeps the staging dir for debugging.
  bool resume;           // resume=1: continue an interrupted extraction.
  bool resume_verify;    // resume_verify=1: re-check CRC32 of already done files.
  int web_port;          // web_port=0 disables the status page.
  int web_linger;        // seconds the status page stays up after the queue.
};

int Ps5LastWriteErrno=0;

struct LockGuard
{
  int fd;
  std::string path;

  LockGuard():fd(-1),path(UNRAR_DATA_DIR "/unrar.lock") {}
  ~LockGuard()
  {
    if (fd>=0)
      close(fd);
  }

  void Release()
  {
    if (fd>=0)
      close(fd);
    fd=-1;
  }

  bool Acquire()
  {
    fd=open(path.c_str(),O_WRONLY|O_CREAT,0666);
    if (fd<0)
      return false;

    struct flock Lock;
    memset(&Lock,0,sizeof(Lock));
    Lock.l_type=F_WRLCK;
    Lock.l_whence=SEEK_SET;
    if (fcntl(fd,F_SETLK,&Lock)!=0)
    {
      close(fd);
      fd=-1;
      return false;
    }

    ftruncate(fd,0);
    char Pid[32];
    int Len=snprintf(Pid,sizeof(Pid),"%d\n",(int)getpid());
    if (Len>0)
      write(fd,Pid,(size_t)Len);
    return true;
  }
};

static int LastNotifiedProgress=-10;
static int ProgressInterval=10;
static const char *ProgressLabel="extraction";
static cpuset_t OriginalCpuAffinity;
static bool HaveOriginalCpuAffinity=false;
static bool CpuAffinityApplied=false;

static bool EndsWithNoCase(const std::string &Value,const std::string &Suffix)
{
  if (Value.size()<Suffix.size())
    return false;
  size_t Offset=Value.size()-Suffix.size();
  for (size_t I=0;I<Suffix.size();I++)
    if (std::tolower((unsigned char)Value[Offset+I])!=std::tolower((unsigned char)Suffix[I]))
      return false;
  return true;
}

static std::string Trim(const std::string &Value)
{
  size_t Start=0;
  while (Start<Value.size() && std::isspace((unsigned char)Value[Start]))
    Start++;

  size_t End=Value.size();
  while (End>Start && std::isspace((unsigned char)Value[End-1]))
    End--;

  return Value.substr(Start,End-Start);
}

static std::string ToLowerAscii(const std::string &Value)
{
  std::string Lower=Value;
  for (size_t I=0;I<Lower.size();I++)
    Lower[I]=(char)std::tolower((unsigned char)Lower[I]);
  return Lower;
}

static std::string JoinPath(const std::string &Left,const std::string &Right)
{
  if (Left.empty() || Right.empty() || Right[0]=='/')
    return Left.empty() ? Right:Left;
  if (Left[Left.size()-1]=='/')
    return Left+Right;
  return Left+"/"+Right;
}

static std::string BaseName(const std::string &Path)
{
  size_t Pos=Path.find_last_of('/');
  return Pos==std::string::npos ? Path:Path.substr(Pos+1);
}

static bool LooksLikeTitleIdAt(const std::string &Text,size_t Pos)
{
  if (Pos+9>Text.size())
    return false;
  for (size_t I=0;I<4;I++)
    if (!std::isupper((unsigned char)Text[Pos+I]))
      return false;
  for (size_t I=4;I<9;I++)
    if (!std::isdigit((unsigned char)Text[Pos+I]))
      return false;
  return true;
}

static bool FindTitleIdInText(const std::string &Text,std::string &TitleId)
{
  for (size_t I=0;I<Text.size();I++)
  {
    if (LooksLikeTitleIdAt(Text,I))
    {
      TitleId=Text.substr(I,9);
      return true;
    }
  }
  return false;
}

static std::string DirName(const std::string &Path)
{
  size_t Pos=Path.find_last_of('/');
  if (Pos==std::string::npos)
    return ".";
  if (Pos==0)
    return "/";
  return Path.substr(0,Pos);
}

static bool PathExists(const std::string &Path);
static bool RemoveTree(const std::string &Path,std::string &Error);
static void LogLine(const char *Fmt,...) __attribute__((format(printf,1,2)));

enum NormalizeResult
{
  NORMALIZE_ERROR,
  NORMALIZE_INSTALLED,
  NORMALIZE_SKIPPED
};

enum ArchiveType
{
  ARCHIVE_UNKNOWN,
  ARCHIVE_RAR,
  ARCHIVE_7Z,
  ARCHIVE_ZIP
};

static const char *ArchiveTypeName(ArchiveType Type)
{
  switch(Type)
  {
    case ARCHIVE_RAR: return "rar";
    case ARCHIVE_7Z: return "7z";
    case ARCHIVE_ZIP: return "zip";
    default: return "unknown";
  }
}

static bool ShouldSkipExistingInstallBeforeExtract(const PayloadConfig &Cfg,
                                                   const std::string &ArchivePath,
                                                   std::string &TitleId,
                                                   std::string &FinalPath)
{
  if (!FindTitleIdInText(BaseName(ArchivePath),TitleId) &&
      !FindTitleIdInText(ArchivePath,TitleId))
    return false;

  FinalPath=JoinPath(Cfg.extract_location,TitleId+"-app");
  return PathExists(FinalPath);
}

static bool PathExists(const std::string &Path)
{
  struct stat St;
  return stat(Path.c_str(),&St)==0;
}

static bool IsDirPath(const std::string &Path)
{
  struct stat St;
  return stat(Path.c_str(),&St)==0 && S_ISDIR(St.st_mode);
}

static bool MkdirAll(const std::string &Path)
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

static bool ReadSmallFile(const std::string &Path,std::string &Data,size_t MaxSize=1024*1024)
{
  int Fd=open(Path.c_str(),O_RDONLY);
  if (Fd<0)
    return false;

  Data.clear();
  char Buf[4096];
  while (Data.size()<MaxSize)
  {
    ssize_t ReadSize=read(Fd,Buf,sizeof(Buf));
    if (ReadSize<0)
    {
      close(Fd);
      return false;
    }
    if (ReadSize==0)
      break;
    Data.append(Buf,(size_t)ReadSize);
  }
  close(Fd);
  return true;
}

static bool ReadFilePrefix(const std::string &Path,unsigned char *Buf,size_t BufSize,size_t &ReadSize)
{
  ReadSize=0;
  int Fd=open(Path.c_str(),O_RDONLY);
  if (Fd<0)
    return false;
  ssize_t Got=read(Fd,Buf,BufSize);
  close(Fd);
  if (Got<0)
    return false;
  ReadSize=(size_t)Got;
  return true;
}

static ArchiveType DetectArchiveType(const std::string &Path)
{
  unsigned char Magic[8];
  size_t MagicSize=0;
  if (ReadFilePrefix(Path,Magic,sizeof(Magic),MagicSize))
  {
    if (MagicSize>=7 &&
        Magic[0]==0x52 && Magic[1]==0x61 && Magic[2]==0x72 && Magic[3]==0x21 &&
        Magic[4]==0x1a && Magic[5]==0x07 && (Magic[6]==0x00 || Magic[6]==0x01))
      return ARCHIVE_RAR;
    if (MagicSize>=6 &&
        Magic[0]==0x37 && Magic[1]==0x7a && Magic[2]==0xbc &&
        Magic[3]==0xaf && Magic[4]==0x27 && Magic[5]==0x1c)
      return ARCHIVE_7Z;
    if (MagicSize>=4 && Magic[0]==0x50 && Magic[1]==0x4b &&
        ((Magic[2]==0x03 && Magic[3]==0x04) || (Magic[2]==0x05 && Magic[3]==0x06)))
      return ARCHIVE_ZIP;
  }

  std::string Name=ToLowerAscii(BaseName(Path));
  if (EndsWithNoCase(Name,".rar") ||
      (Name.size()>4 && Name[Name.size()-4]=='.' && Name[Name.size()-3]=='r' &&
       std::isdigit((unsigned char)Name[Name.size()-2]) &&
       std::isdigit((unsigned char)Name[Name.size()-1])))
    return ARCHIVE_RAR;
  if (EndsWithNoCase(Name,".7z") || EndsWithNoCase(Name,".7z.001"))
    return ARCHIVE_7Z;
  if (EndsWithNoCase(Name,".zip"))
    return ARCHIVE_ZIP;
  return ARCHIVE_UNKNOWN;
}

static bool WriteTextFile(const std::string &Path,const char *Data)
{
  int Fd=open(Path.c_str(),O_WRONLY|O_CREAT|O_TRUNC,0666);
  if (Fd<0)
    return false;

  size_t Len=strlen(Data);
  const char *Ptr=Data;
  while (Len>0)
  {
    ssize_t Written=write(Fd,Ptr,Len);
    if (Written<=0)
    {
      close(Fd);
      return false;
    }
    Ptr+=Written;
    Len-=(size_t)Written;
  }
  close(Fd);
  return true;
}

// Single table of every config key (old and new). Both the USB/sidecar
// config detection and the parser use it, so a config file that only sets
// newer keys (e.g. just test_only=1) is still recognized.
static const char *const KnownConfigKeys[]=
{
  "filename","archive_location","archive_password","rar_location","rar_password",
  "delete_after","extract_location","threads","nice","cpu_mask","progress",
  "test_only","space_check","cleanup_on_error",
  "resume","resume_verify","web_port","web_linger"
};

static bool IsKnownConfigKey(const std::string &Key)
{
  for (size_t I=0;I<sizeof(KnownConfigKeys)/sizeof(KnownConfigKeys[0]);I++)
    if (Key==KnownConfigKeys[I])
      return true;
  return false;
}

// Splits one config line into a normalized key (lower case, no BOM, trimmed)
// and value. Handles CRLF (via Trim), a UTF-8 BOM on the first line, full
// line comments (# or ;) and, for keys whose values are numbers or booleans,
// trailing " # comment" / " ; comment". Password, filename and path values
// are kept verbatim (they may legitimately contain # or ;).
static bool ParseConfigLine(std::string Line,std::string &Key,std::string &Value)
{
  if (Line.size()>=3 && (unsigned char)Line[0]==0xef && (unsigned char)Line[1]==0xbb &&
      (unsigned char)Line[2]==0xbf)
    Line.erase(0,3);
  Line=Trim(Line);
  if (Line.empty() || Line[0]=='#' || Line[0]==';' || Line[0]=='[')
    return false;
  size_t Eq=Line.find('=');
  if (Eq==std::string::npos)
    return false;
  Key=ToLowerAscii(Trim(Line.substr(0,Eq)));
  Value=Trim(Line.substr(Eq+1));
  bool Verbatim=Key=="filename" || Key=="archive_location" || Key=="archive_password" ||
                Key=="rar_location" || Key=="rar_password" || Key=="extract_location";
  if (!Verbatim)
  {
    for (size_t I=0;I<Value.size();I++)
      if ((Value[I]=='#' || Value[I]==';') && (I==0 || std::isspace((unsigned char)Value[I-1])))
      {
        Value=Trim(Value.substr(0,I));
        break;
      }
  }
  return true;
}

static bool ConfigLooksValid(const std::string &Path)
{
  std::string Data;
  if (!ReadSmallFile(Path,Data))
    return false;

  size_t Pos=0;
  while (Pos<Data.size())
  {
    size_t End=Data.find('\n',Pos);
    std::string Line=Data.substr(Pos,End==std::string::npos ? std::string::npos:End-Pos);
    Pos=End==std::string::npos ? Data.size():End+1;

    std::string Key,Value;
    if (ParseConfigLine(Line,Key,Value) && IsKnownConfigKey(Key))
      return true;
  }
  return false;
}

static void Notify(const char *Fmt,...) __attribute__((format(printf,1,2)));
static void Notify(const char *Fmt,...)
{
  notify_request_t Req;
  memset(&Req,0,sizeof(Req));

  va_list Args;
  va_start(Args,Fmt);
  vsnprintf(Req.message,sizeof(Req.message),Fmt,Args);
  va_end(Args);

  sceKernelSendNotificationRequest(0,&Req,sizeof(Req),0);
}

static void LogLine(const char *Fmt,...)
{
  if (!MkdirAll(UNRAR_DATA_DIR))
    return;

  int Fd=open(UNRAR_DATA_DIR "/unrar.log",O_WRONLY|O_CREAT|O_APPEND,0666);
  if (Fd<0)
    return;

  char Msg[2048];
  va_list Args;
  va_start(Args,Fmt);
  int Len=vsnprintf(Msg,sizeof(Msg),Fmt,Args);
  va_end(Args);

  if (Len>0)
  {
    size_t Size=(size_t)std::min(Len,(int)sizeof(Msg)-2);
    Msg[Size]=0;
    Ps5StatusLog(Msg);
    Msg[Size++]='\n';
    write(Fd,Msg,Size);
  }
  close(Fd);
}

static uint64 NowMs()
{
  struct timespec Ts;
  if (clock_gettime(CLOCK_MONOTONIC,&Ts)!=0)
    return 0;
  return (uint64)Ts.tv_sec*1000+(uint64)Ts.tv_nsec/1000000;
}

extern "C" void Ps5UnrarProgress(int Percent)
{
  if (Percent<0)
    return;
  if (Percent>100)
    Percent=100;
  Ps5StatusPercent(Percent);
#ifdef PS5_HOST_TEST
  {
    // Host tests only: slow extraction down so it can be killed mid-archive.
    static int LastThrottled=-1;
    const char *T=getenv("PS5_TEST_THROTTLE_MS");
    if (T!=NULL && Percent!=LastThrottled)
    {
      LastThrottled=Percent;
      usleep((useconds_t)atoi(T)*1000);
    }
  }
#endif

  int Interval=ProgressInterval<1 ? 10:ProgressInterval;
  int Bucket=(Percent/Interval)*Interval;
  if (Percent==100)
    Bucket=100;

  if (Bucket>=LastNotifiedProgress+Interval || Bucket==100 && LastNotifiedProgress<100)
  {
    LastNotifiedProgress=Bucket;
    Notify("UnRAR: %s %d%%",ProgressLabel,Bucket);
  }
}

static void AddUsbConfigRoot(const std::string &UsbRoot,std::vector<std::string> &Roots)
{
  if (!IsDirPath(UsbRoot))
    return;

  Roots.push_back(UsbRoot);
}

static void CollectUsbConfigRoots(std::vector<std::string> &Roots)
{
#ifdef PS5_HOST_TEST
  // Host tests only: simulate a USB stick at this directory.
  const char *TestRoot=getenv("PS5_TEST_USB_ROOT");
  if (TestRoot!=NULL && *TestRoot!=0)
  {
    AddUsbConfigRoot(TestRoot,Roots);
    return;
  }
#endif
  AddUsbConfigRoot("/mnt/usb0",Roots);
  AddUsbConfigRoot("/mnt/usb1",Roots);
  AddUsbConfigRoot("/mnt/usb2",Roots);
  AddUsbConfigRoot("/mnt/usb3",Roots);
  AddUsbConfigRoot("/mnt/usb4",Roots);
  AddUsbConfigRoot("/mnt/usb5",Roots);
  AddUsbConfigRoot("/mnt/usb6",Roots);
  AddUsbConfigRoot("/mnt/usb7",Roots);
  AddUsbConfigRoot("/mnt/usb",Roots);
  AddUsbConfigRoot("/usb0",Roots);
  AddUsbConfigRoot("/usb1",Roots);
}

static std::string SelectNamedConfigPath(const std::string &ConfigName)
{
  std::vector<std::string> Roots;
  CollectUsbConfigRoots(Roots);

  for (size_t I=0;I<Roots.size();I++)
  {
    std::string Path=JoinPath(Roots[I],"unrar/"+ConfigName);
    if (ConfigLooksValid(Path))
      return Path;
  }

  for (size_t I=0;I<Roots.size();I++)
  {
    std::string Path=JoinPath(Roots[I],ConfigName);
    if (ConfigLooksValid(Path))
      return Path;
  }

  std::string InternalPath=JoinPath(UNRAR_DATA_DIR,ConfigName);
  if (ConfigLooksValid(InternalPath))
    return InternalPath;

  return "";
}

static std::string SelectConfigPath()
{
  std::string Path=SelectNamedConfigPath("config.ini");
  if (!Path.empty())
    return Path;

  return UNRAR_CONFIG;
}

static bool EnsureDefaultConfig(const std::string &ConfigPath,std::string &Error)
{
  if (!MkdirAll(UNRAR_DATA_DIR))
  {
    Error="failed to create " UNRAR_DATA_DIR;
    return false;
  }

  if (ConfigPath!=UNRAR_CONFIG || PathExists(UNRAR_CONFIG))
    return true;

  static const char DefaultConfig[]=
    "filename=\n"
    "archive_location=/data/unrar\n"
    "archive_password=\n"
    "delete_after=0\n"
    "extract_location=/data/homebrew\n"
    "threads=0\n"
    "nice=-20\n"
    "cpu_mask=0\n"
    "progress=10\n"
    "test_only=0\n"
    "space_check=1\n"
    "cleanup_on_error=1\n"
    "resume=1\n"
    "resume_verify=0\n"
    "web_port=8080\n"
    "web_linger=60\n";

  if (!WriteTextFile(UNRAR_CONFIG,DefaultConfig))
  {
    Error="failed to create " UNRAR_CONFIG;
    return false;
  }
  return true;
}

static bool ParseBool(const std::string &Value)
{
  std::string V=ToLowerAscii(Value);
  return V=="1" || V=="true" || V=="yes" || V=="on";
}

static void ApplyConfigData(PayloadConfig &Cfg,const std::string &Data,bool AllowFilenames)
{
  size_t Pos=0;
  while (Pos<Data.size())
  {
    size_t End=Data.find('\n',Pos);
    std::string Line=Data.substr(Pos,End==std::string::npos ? std::string::npos:End-Pos);
    Pos=End==std::string::npos ? Data.size():End+1;

    std::string Key,Value;
    if (!ParseConfigLine(Line,Key,Value))
      continue;
    if (Key=="filename")
    {
      if (AllowFilenames && !Value.empty())
        Cfg.filenames.push_back(Value);
    }
    else if ((Key=="archive_location" || Key=="rar_location") && !Value.empty())
      Cfg.archive_location=Value;
    else if (Key=="archive_password" || Key=="rar_password")
      Cfg.archive_password=Value;
    else if (Key=="delete_after")
      Cfg.delete_after=ParseBool(Value);
    else if (Key=="extract_location" && !Value.empty())
      Cfg.extract_location=Value;
    else if (Key=="threads")
      Cfg.threads=(uint)strtoul(Value.c_str(),NULL,10);
    else if (Key=="nice")
      Cfg.nice=atoi(Value.c_str());
    else if (Key=="cpu_mask")
      Cfg.cpu_mask=strtoull(Value.c_str(),NULL,0);
    else if (Key=="test_only")
      Cfg.test_only=ParseBool(Value);
    else if (Key=="space_check")
      Cfg.space_check=Value.empty() ? true:ParseBool(Value);
    else if (Key=="cleanup_on_error")
      Cfg.cleanup_on_error=Value.empty() ? true:ParseBool(Value);
    else if (Key=="resume")
      Cfg.resume=Value.empty() ? true:ParseBool(Value);
    else if (Key=="resume_verify")
      Cfg.resume_verify=ParseBool(Value);
    else if (Key=="web_port")
    {
      int Port=Value.empty() ? 8080:atoi(Value.c_str());
      Cfg.web_port=(Port<0 || Port>65535) ? 0:Port;
    }
    else if (Key=="web_linger")
    {
      int Linger=atoi(Value.c_str());
      Cfg.web_linger=Linger<0 ? 0:(Linger>3600 ? 3600:Linger);
    }
    else if (Key=="progress")
    {
      Cfg.progress=atoi(Value.c_str());
      if (Cfg.progress<1)
        Cfg.progress=1;
      if (Cfg.progress>100)
        Cfg.progress=100;
    }
  }
}

static bool LoadConfig(PayloadConfig &Cfg,std::string &Error)
{
  Cfg.filenames.clear();
  Cfg.config_path=SelectConfigPath();
  Cfg.archive_location=UNRAR_DATA_DIR;
  Cfg.archive_password.clear();
  Cfg.delete_after=false;
  Cfg.extract_location=DEFAULT_EXTRACT_LOCATION;
  Cfg.threads=0;
  Cfg.nice=-20;
  Cfg.cpu_mask=0;
  Cfg.progress=10;
  Cfg.test_only=false;
  Cfg.space_check=true;
  Cfg.cleanup_on_error=true;
  Cfg.resume=true;
  Cfg.resume_verify=false;
  Cfg.web_port=8080;
  Cfg.web_linger=60;

  if (!EnsureDefaultConfig(Cfg.config_path,Error))
    return false;

  std::string Data;
  if (!ReadSmallFile(Cfg.config_path,Data))
  {
    Error="failed to read "+Cfg.config_path;
    return false;
  }

  ApplyConfigData(Cfg,Data,true);
  return true;
}

static bool ApplyConfigFile(PayloadConfig &Cfg,const std::string &ConfigPath,
                            bool AllowFilenames,std::string &Error)
{
  std::string Data;
  if (!ReadSmallFile(ConfigPath,Data))
  {
    Error="failed to read "+ConfigPath;
    return false;
  }
  ApplyConfigData(Cfg,Data,AllowFilenames);
  return true;
}

static void ApplySchedulingConfig(const PayloadConfig &Cfg)
{
  if (Cfg.nice>=-20 && Cfg.nice<=20)
  {
    if (setpriority(PRIO_PROCESS,0,Cfg.nice)==0)
      LogLine("priority nice=%d result=ok",Cfg.nice);
    else
      LogLine("priority nice=%d result=fail errno=%d",Cfg.nice,errno);
  }

  if (Cfg.cpu_mask!=0)
  {
    cpuset_t Mask;
    CPU_ZERO(&Mask);
    for (uint Cpu=0;Cpu<64;Cpu++)
      if ((Cfg.cpu_mask & ((uint64)1<<Cpu))!=0)
        CPU_SET(Cpu,&Mask);

    if (!HaveOriginalCpuAffinity &&
        cpuset_getaffinity(CPU_LEVEL_WHICH,CPU_WHICH_PID,getpid(),
                           sizeof(OriginalCpuAffinity),&OriginalCpuAffinity)==0)
      HaveOriginalCpuAffinity=true;

    if (cpuset_setaffinity(CPU_LEVEL_WHICH,CPU_WHICH_PID,getpid(),sizeof(Mask),&Mask)==0)
    {
      CpuAffinityApplied=true;
      LogLine("cpu_mask=0x%llx result=ok",(unsigned long long)Cfg.cpu_mask);
    }
    else
      LogLine("cpu_mask=0x%llx result=fail errno=%d",(unsigned long long)Cfg.cpu_mask,errno);
  }
  else if (CpuAffinityApplied && HaveOriginalCpuAffinity)
  {
    if (cpuset_setaffinity(CPU_LEVEL_WHICH,CPU_WHICH_PID,getpid(),
                           sizeof(OriginalCpuAffinity),&OriginalCpuAffinity)==0)
    {
      CpuAffinityApplied=false;
      LogLine("cpu_mask=0x0 result=ok");
    }
    else
      LogLine("cpu_mask=0x0 result=fail errno=%d",errno);
  }
}

static bool IsDiscoverableArchiveName(const std::string &Name)
{
  std::string Lower=ToLowerAscii(Name);
  return EndsWithNoCase(Lower,".rar") ||
         EndsWithNoCase(Lower,".7z") ||
         EndsWithNoCase(Lower,".7z.001") ||
         EndsWithNoCase(Lower,".zip");
}

static void CollectArchiveFiles(const std::string &Root,std::vector<std::string> &Paths,int Depth=0)
{
  if (Depth>8 || BaseName(Root)==STAGING_DIR_NAME)
    return;

  DIR *Dir=opendir(Root.c_str());
  if (Dir==NULL)
    return;

  for (;;)
  {
    struct dirent *Entry=readdir(Dir);
    if (Entry==NULL)
      break;

    std::string Name=Entry->d_name;
    if (Name=="." || Name==".." || (!Name.empty() && Name[0]=='.'))
      continue;

    std::string FullPath=JoinPath(Root,Name);
    struct stat St;
    if (lstat(FullPath.c_str(),&St)!=0)
      continue;

    if (S_ISDIR(St.st_mode))
    {
      CollectArchiveFiles(FullPath,Paths,Depth+1);
      continue;
    }

    if (S_ISREG(St.st_mode) && IsDiscoverableArchiveName(Name))
      Paths.push_back(FullPath);
  }
  closedir(Dir);
}

static bool FindArchiveFiles(const std::string &ArchiveLocation,std::vector<std::string> &Paths,
                             std::string &Error)
{
  if (!IsDirPath(ArchiveLocation))
  {
    Error="failed to open archive_location: "+ArchiveLocation;
    return false;
  }

  Paths.clear();
  CollectArchiveFiles(ArchiveLocation,Paths);

  if (Paths.empty())
  {
    Error="no .rar, .7z or .zip file found under "+ArchiveLocation;
    return false;
  }

  std::sort(Paths.begin(),Paths.end());
  return true;
}

static bool ResolveConfiguredArchivePaths(const PayloadConfig &Cfg,std::vector<std::string> &ArchivePaths,std::string &Error)
{
  ArchivePaths.clear();
  if (Cfg.filenames.empty())
  {
    if (!FindArchiveFiles(Cfg.archive_location,ArchivePaths,Error))
      return false;
    return true;
  }

  for (size_t I=0;I<Cfg.filenames.size();I++)
  {
    const std::string &Filename=Cfg.filenames[I];
    if (Filename.empty())
      continue;

    std::string ArchivePath=Filename[0]=='/' ? Filename:JoinPath(Cfg.archive_location,Filename);
    if (!PathExists(ArchivePath))
    {
      Error="archive not found: "+ArchivePath;
      return false;
    }
    ArchivePaths.push_back(ArchivePath);
  }

  if (ArchivePaths.empty())
  {
    Error="no archive configured";
    return false;
  }
  return true;
}

static bool RemoveTree(const std::string &Path,std::string &Error)
{
  struct stat St;
  if (lstat(Path.c_str(),&St)!=0)
    return errno==ENOENT;

  if (S_ISDIR(St.st_mode))
  {
    DIR *Dir=opendir(Path.c_str());
    if (Dir==NULL)
    {
      Error="failed to open directory: "+Path;
      return false;
    }
    for (;;)
    {
      struct dirent *Entry=readdir(Dir);
      if (Entry==NULL)
        break;
      std::string Name=Entry->d_name;
      if (Name=="." || Name=="..")
        continue;
      if (!RemoveTree(JoinPath(Path,Name),Error))
      {
        closedir(Dir);
        return false;
      }
    }
    closedir(Dir);
    if (rmdir(Path.c_str())!=0)
    {
      Error="failed to remove directory: "+Path;
      return false;
    }
    return true;
  }

  if (unlink(Path.c_str())!=0)
  {
    Error="failed to remove file: "+Path;
    return false;
  }
  return true;
}

static bool MovePath(const std::string &From,const std::string &To,std::string &Error)
{
  if (rename(From.c_str(),To.c_str())==0)
    return true;

  Error="failed to move "+From+" to "+To;
  return false;
}

static bool MoveDirectoryContents(const std::string &From,const std::string &To,std::string &Error)
{
  if (!MkdirAll(To))
  {
    Error="failed to create "+To;
    return false;
  }

  DIR *Dir=opendir(From.c_str());
  if (Dir==NULL)
  {
    Error="failed to open staging directory";
    return false;
  }

  for (;;)
  {
    struct dirent *Entry=readdir(Dir);
    if (Entry==NULL)
      break;
    std::string Name=Entry->d_name;
    if (Name=="." || Name=="..")
      continue;
    if (!MovePath(JoinPath(From,Name),JoinPath(To,Name),Error))
    {
      closedir(Dir);
      return false;
    }
  }
  closedir(Dir);
  return true;
}

static bool FindParamJson(const std::string &Root,std::string &ParamPath,int Depth=0)
{
  if (Depth>8)
    return false;

  std::string Candidate=JoinPath(Root,"sce_sys/param.json");
  if (PathExists(Candidate))
  {
    ParamPath=Candidate;
    return true;
  }

  DIR *Dir=opendir(Root.c_str());
  if (Dir==NULL)
    return false;

  for (;;)
  {
    struct dirent *Entry=readdir(Dir);
    if (Entry==NULL)
      break;
    std::string Name=Entry->d_name;
    if (Name=="." || Name=="..")
      continue;
    std::string Child=JoinPath(Root,Name);
    if (IsDirPath(Child) && FindParamJson(Child,ParamPath,Depth+1))
    {
      closedir(Dir);
      return true;
    }
  }
  closedir(Dir);
  return false;
}

static bool ExtractJsonString(const std::string &Json,const char *Key,std::string &Value)
{
  std::string Needle="\"";
  Needle+=Key;
  Needle+="\"";

  size_t Pos=Json.find(Needle);
  if (Pos==std::string::npos)
    return false;
  Pos=Json.find(':',Pos+Needle.size());
  if (Pos==std::string::npos)
    return false;
  Pos=Json.find('"',Pos+1);
  if (Pos==std::string::npos)
    return false;

  size_t End=Pos+1;
  std::string Out;
  while (End<Json.size())
  {
    char Ch=Json[End++];
    if (Ch=='\\' && End<Json.size())
    {
      Out+=Json[End++];
      continue;
    }
    if (Ch=='"')
    {
      Value=Out;
      return true;
    }
    Out+=Ch;
  }
  return false;
}

static bool ReadTitleId(const std::string &ParamPath,std::string &TitleId,std::string &Error)
{
  std::string Json;
  if (!ReadSmallFile(ParamPath,Json))
  {
    Error="failed to read "+ParamPath;
    return false;
  }

  if (ExtractJsonString(Json,"titleId",TitleId) ||
      ExtractJsonString(Json,"title_id",TitleId) ||
      ExtractJsonString(Json,"TITLE_ID",TitleId))
    return true;

  Error="TitleID not found in "+ParamPath;
  return false;
}

static const char *ExitReason(RAR_EXIT Code)
{
  switch(Code)
  {
    case RARX_SUCCESS: return "success";
    case RARX_WARNING: return "warning";
    case RARX_FATAL: return "fatal extraction error";
    case RARX_CRC: return "checksum error";
    case RARX_LOCK: return "archive lock error";
    case RARX_WRITE: return "write error";
    case RARX_OPEN: return "open error";
    case RARX_USERERROR: return "bad command or config";
    case RARX_MEMORY: return "out of memory";
    case RARX_CREATE: return "file create error";
    case RARX_NOFILES: return "no files extracted";
    case RARX_BADPWD: return "bad password";
    case RARX_READ: return "read error";
    case RARX_BADARC: return "bad archive";
    case RARX_USERBREAK: return "user break";
  }
  return "unknown error";
}

// Detailed diagnostics collected from UnRAR UI callbacks (see uisilent.cpp).
struct RarDiagState
{
  bool PasswordRequested;
  bool BadPassword;
  bool Crc;
  bool CrcEnc;
  bool CrcPacked;
  bool MissingVolume;
  bool UnexpEof;
  bool BrokenHeader;
  bool CreateError;
  bool WriteError;
  int IoErrno;
  bool Memory;
  bool UnknownMethod;
  bool ReadError;
  unsigned MessagesLogged;
  std::string MissingVolumeName;
  std::string FailedFile;
  std::string CurrentFile;
};

static RarDiagState RarDiag;

static void ResetRarDiag()
{
  RarDiag=RarDiagState();
  RarDiag.PasswordRequested=RarDiag.BadPassword=RarDiag.Crc=RarDiag.CrcEnc=false;
  RarDiag.CrcPacked=RarDiag.MissingVolume=RarDiag.UnexpEof=RarDiag.BrokenHeader=false;
  RarDiag.CreateError=RarDiag.WriteError=RarDiag.Memory=RarDiag.UnknownMethod=false;
  RarDiag.ReadError=false;
  RarDiag.IoErrno=0;
  RarDiag.MessagesLogged=0;
}

static std::string WideToUtf8Str(const wchar *Str)
{
  std::string Out;
  if (Str!=NULL && *Str!=0)
    WideToChar(std::wstring(Str),Out);
  return Out;
}

// Archive-relative name in UnRAR messages may be prefixed by the archive
// path; keep it as reported.
static void SetRarFailedFile(const wchar *Name)
{
  if (RarDiag.FailedFile.empty())
    RarDiag.FailedFile=WideToUtf8Str(Name);
}

void Ps5RarFileStart(const std::wstring &FileName)
{
  WideToChar(FileName,RarDiag.CurrentFile);
  Ps5StatusCurrentFile(RarDiag.CurrentFile);
}

void Ps5RarPasswordRequested(int Type,const std::wstring &FileName)
{
  RarDiag.PasswordRequested=true;
  if (RarDiag.FailedFile.empty() && Type==UIPASSWORD_FILE)
    WideToChar(FileName,RarDiag.FailedFile);
}

void Ps5RarUiMessage(int Code,const wchar *Str0,const wchar *Str1)
{
  int SavedErrno=errno;
  switch((UIMESSAGE_CODE)Code)
  {
    case UIERROR_CHECKSUM: RarDiag.Crc=true; SetRarFailedFile(Str1); break;
    case UIERROR_CHECKSUMENC: RarDiag.CrcEnc=true; SetRarFailedFile(Str1); break;
    case UIERROR_CHECKSUMPACKED: RarDiag.CrcPacked=true; SetRarFailedFile(Str1); break;
    case UIERROR_BADPSW:
    case UIWAIT_BADPSW: RarDiag.BadPassword=true; SetRarFailedFile(Str1); break;
    case UIERROR_MISSINGVOL:
      RarDiag.MissingVolume=true;
      if (RarDiag.MissingVolumeName.empty())
        RarDiag.MissingVolumeName=WideToUtf8Str(Str0);
      break;
    case UIERROR_UNEXPEOF: RarDiag.UnexpEof=true; break;
    case UIERROR_ARCBROKEN: case UIERROR_HEADERBROKEN: case UIERROR_MHEADERBROKEN:
    case UIERROR_FHEADERBROKEN: case UIERROR_BADARCHIVE:
      RarDiag.BrokenHeader=true; break;
    case UIERROR_FILECREATE: case UIERROR_DIRCREATE:
      RarDiag.CreateError=true; RarDiag.IoErrno=SavedErrno; SetRarFailedFile(Str1); break;
    case UIERROR_FILEWRITE:
      RarDiag.WriteError=true; RarDiag.IoErrno=SavedErrno; SetRarFailedFile(Str1); break;
    case UIERROR_FILEREAD: RarDiag.ReadError=true; break;
    case UIERROR_MEMORY: case UIERROR_DICTOUTMEM: case UIERROR_EXTRDICTOUTMEM:
      RarDiag.Memory=true; break;
    case UIERROR_UNKNOWNMETHOD: case UIERROR_UNKNOWNENCMETHOD: case UIERROR_NEWRARFORMAT:
      RarDiag.UnknownMethod=true; SetRarFailedFile(Str1); break;
    default: break;
  }

  bool IsError=Code<(int)UIMSG_FIRST || Code==(int)UIWAIT_BADPSW;
  if (IsError && Code!=(int)UIERROR_INCERRCOUNT && RarDiag.MessagesLogged<20)
  {
    RarDiag.MessagesLogged++;
    LogLine("rar_message code=%d arg0=%s arg1=%s",Code,WideToUtf8Str(Str0).c_str(),
            WideToUtf8Str(Str1).c_str());
  }
  errno=SavedErrno;
}

static void ClassifyRarResult(int ExitCode,bool PasswordSet,Ps5ArchiveResult &R)
{
  R.failed_file=RarDiag.FailedFile;
  if (RarDiag.MissingVolume)
  {
    R.SetError(PS5E_MISSING_VOLUME,"missing RAR volume");
    R.missing_volume=RarDiag.MissingVolumeName;
  }
  else if (RarDiag.PasswordRequested && !PasswordSet)
    R.SetError(PS5E_MISSING_PASSWORD,"archive is encrypted, set archive_password=");
  else if (RarDiag.BadPassword)
    R.SetError(PS5E_BAD_PASSWORD,"wrong password");
  else if ((RarDiag.WriteError || RarDiag.CreateError) && RarDiag.IoErrno==ENOSPC)
    R.SetError(PS5E_NO_SPACE,"no space left on device");
  else if (RarDiag.CrcEnc)
  {
    R.SetError(PS5E_BAD_DATA,"checksum error in encrypted file (wrong password or corrupt data)");
    R.encrypted=true;
  }
  else if (RarDiag.Crc)
    R.SetError(PS5E_BAD_DATA,"checksum error (corrupt data)");
  else if (RarDiag.CrcPacked)
    R.SetError(PS5E_BAD_DATA,"packed data checksum error (corrupt volume)");
  else if (RarDiag.UnexpEof)
    R.SetError(PS5E_BAD_ARCHIVE,"unexpected end of archive (truncated file)");
  else if (RarDiag.BrokenHeader)
    R.SetError(PS5E_BAD_ARCHIVE,"broken archive headers");
  else if (RarDiag.UnknownMethod)
    R.SetError(PS5E_UNKNOWN_FORMAT,"unsupported RAR compression or encryption method");
  else if (RarDiag.Memory)
    R.SetError(PS5E_NO_MEMORY,"out of memory");
  else if (RarDiag.CreateError)
    R.SetError(PS5E_CREATE,std::string("cannot create output file: ")+strerror(RarDiag.IoErrno));
  else if (RarDiag.WriteError)
    R.SetError(PS5E_WRITE,std::string("write error: ")+strerror(RarDiag.IoErrno));
  else if (RarDiag.ReadError)
    R.SetError(PS5E_READ,"read error");
  else
  {
    switch(ExitCode)
    {
      case RARX_SUCCESS:
      case RARX_WARNING:
        R.SetSuccess();
        R.code=ExitCode;
        if (ExitCode==RARX_WARNING)
          R.reason="warning";
        R.failed_file.clear();
        return;
      case RARX_CRC: R.SetError(PS5E_BAD_DATA,"checksum error (corrupt data)"); break;
      case RARX_BADPWD: R.SetError(PS5E_BAD_PASSWORD,"wrong password"); break;
      case RARX_OPEN: R.SetError(PS5E_READ,"cannot open archive"); break;
      case RARX_BADARC: R.SetError(PS5E_BAD_ARCHIVE,"bad archive"); break;
      case RARX_MEMORY: R.SetError(PS5E_NO_MEMORY,"out of memory"); break;
      case RARX_WRITE: R.SetError(PS5E_WRITE,"write error"); break;
      case RARX_CREATE: R.SetError(PS5E_CREATE,"file create error"); break;
      case RARX_READ: R.SetError(PS5E_READ,"read error"); break;
      case RARX_NOFILES: R.SetError(PS5E_NO_FILES,"no files extracted"); break;
      default: R.SetError(PS5E_UNKNOWN,ExitReason((RAR_EXIT)ExitCode)); break;
    }
  }
  if (R.failed_file.empty() && R.error!=PS5E_MISSING_VOLUME)
    R.failed_file=RarDiag.CurrentFile;
}

static int RunUnrarCommand(const std::string &ArchivePath,const std::string &DestPath,
                           const std::string &Password,uint Threads,bool TestOnly)
{
  ErrHandler.Clean();
  ErrHandler.SetSignalHandlers(true);

  std::unique_ptr<CommandData> Cmd(new CommandData);
  Cmd->Command=TestOnly ? L"T":L"X";
  CharToWide(ArchivePath,Cmd->ArcName);
  if (!TestOnly)
  {
    CharToWide(DestPath,Cmd->ExtrPath);
    AddEndSlash(Cmd->ExtrPath);
  }
  Cmd->AddArcName(Cmd->ArcName);
  Cmd->FileArgs.AddString(MASKALL);
  Cmd->AllYes=true;
  Cmd->Overwrite=OVERWRITE_ALL;
  Cmd->DisableCopyright=true;
  Cmd->DisableDone=true;
  Cmd->DisableNames=true;
  if (Threads>0)
    Cmd->Threads=std::min(Threads,MaxPoolThreads);

  if (!Password.empty())
  {
    std::wstring PasswordW;
    UtfToWide(Password.c_str(),PasswordW);
    Cmd->Password.Set(PasswordW.c_str());
  }

  uiInit(SOUND_NOTIFY_OFF);

  try
  {
    CmdExtract Extract(Cmd.get());
    Extract.DoExtract();
  }
  catch (RAR_EXIT ErrCode)
  {
    ErrHandler.SetErrorCode(ErrCode);
  }
  catch (std::bad_alloc&)
  {
    ErrHandler.SetErrorCode(RARX_MEMORY);
  }
  catch (std::length_error&)
  {
    ErrHandler.SetErrorCode(RARX_MEMORY);
  }
  catch (...)
  {
    ErrHandler.SetErrorCode(RARX_FATAL);
  }

  ErrHandler.MainExit=true;
  return ErrHandler.GetErrorCode();
}

static Ps5ArchiveResult RunUnrarExtract(const std::string &ArchivePath,const std::string &DestPath,
                                        const std::string &Password,uint Threads,bool TestOnly)
{
  ResetRarDiag();
  int Code=RunUnrarCommand(ArchivePath,DestPath,Password,Threads,TestOnly);
  Ps5ArchiveResult R;
  ClassifyRarResult(Code,!Password.empty(),R);
  return R;
}

static bool IsParamJsonPath(std::string Path)
{
  for (size_t I=0;I<Path.size();I++)
    Path[I]=Path[I]=='\\' ? '/':(char)std::tolower((unsigned char)Path[I]);
  return Path=="sce_sys/param.json" ||
         (Path.size()>19 && Path.compare(Path.size()-19,19,"/sce_sys/param.json")==0);
}

// Reads RAR headers of all volumes (no decompression) to sum unpacked size
// and detect missing volumes / missing passwords up front.
static bool GetRarInfo(const std::string &ArchivePath,const std::string &Password,Ps5ArchiveInfo &Info)
{
  Info=Ps5ArchiveInfo();
  ResetRarDiag();
  ErrHandler.Clean();
  ErrHandler.SetSignalHandlers(true);
  uiInit(SOUND_NOTIFY_OFF);

  bool Ok=false;
  bool NotRar=false;
  int Code=RARX_SUCCESS;
  try
  {
    std::unique_ptr<CommandData> Cmd(new CommandData);
    Cmd->Command=L"L";
    Cmd->AllYes=true;
    Cmd->DisableCopyright=true;
    Cmd->DisableDone=true;
    Cmd->DisableNames=true;
    if (!Password.empty())
    {
      std::wstring PasswordW;
      UtfToWide(Password.c_str(),PasswordW);
      Cmd->Password.Set(PasswordW.c_str());
    }

    std::wstring ArcNameW;
    std::set<std::string> SeenNames;
    CharToWide(ArchivePath,ArcNameW);
    Archive Arc(Cmd.get());
    if (Arc.WOpen(ArcNameW))
    {
      while (true)
      {
        if (!Arc.IsArchive(true))
        {
          NotRar=true;
          break;
        }
        bool SplitAfter=false;
        bool NextVolume=false;
        while (Arc.ReadHeader()>0)
        {
          HEADER_TYPE HeaderType=Arc.GetHeaderType();
          if (HeaderType==HEAD_ENDARC)
          {
            NextVolume=Arc.EndArcHead.NextVolume;
            break;
          }
          if (HeaderType==HEAD_FILE)
            SplitAfter=Arc.FileHead.SplitAfter;
          if (HeaderType==HEAD_FILE && !Arc.FileHead.SplitBefore)
          {
            std::string Name;
            WideToChar(Arc.FileHead.FileName,Name);
            if (!Arc.FileHead.Dir)
            {
              if (Arc.FileHead.UnknownUnpSize)
                Info.size_unknown=true;
              else if (Arc.FileHead.UnpSize>0)
                Info.unpacked_bytes=Ps5SatAdd(Info.unpacked_bytes,(uint64)Arc.FileHead.UnpSize);
              Info.files++;
              // Same key as the resume hook in extract.cpp (ConvertPath'ed name).
              std::wstring Conv;
              ConvertPath(&Arc.FileHead.FileName,&Conv);
              std::string ConvA;
              WideToChar(Conv,ConvA);
              Ps5NoteMemberName(SeenNames,Info,ConvA);
              if (IsParamJsonPath(Name))
                Info.has_param_json=true;
            }
          }
          Arc.SeekToNext();
        }
        if (!RarDiag.BadPassword && (SplitAfter || NextVolume) &&
            MergeArchive(Arc,NULL,false,'L'))
          Arc.Seek(0,SEEK_SET);
        else
          break;
      }
      Ok=!NotRar;
    }
    else
      Info.open.SetError(PS5E_READ,"cannot open archive file");
  }
  catch (RAR_EXIT ErrCode)
  {
    Code=ErrCode;
  }
  catch (...)
  {
    Code=RARX_FATAL;
  }

  if (RarDiag.PasswordRequested && Password.empty())
  {
    Info.open.SetError(PS5E_MISSING_PASSWORD,"archive headers are encrypted, set archive_password=");
    return false;
  }
  if (RarDiag.BadPassword)
  {
    Info.open.SetError(PS5E_BAD_PASSWORD,"wrong password (cannot decrypt RAR headers)");
    return false;
  }
  if (RarDiag.MissingVolume)
  {
    Info.open.SetError(PS5E_MISSING_VOLUME,"missing RAR volume");
    Info.open.missing_volume=RarDiag.MissingVolumeName;
    return false;
  }
  if (!Ok || Code!=RARX_SUCCESS)
  {
    if (Info.open.error==PS5E_UNKNOWN || Info.open.error==PS5E_NONE)
      Info.open.SetError(NotRar ? PS5E_BAD_ARCHIVE:PS5E_UNKNOWN,
                         NotRar ? "not a RAR archive or broken headers":ExitReason((RAR_EXIT)Code));
    return false;
  }
  Info.known=true;
  Info.open.SetSuccess();
  return true;
}

static NormalizeResult NormalizeExtractedApp(const PayloadConfig &Cfg,const std::string &StagePath,
                                             std::string &TitleId,
                                             std::string &FinalPath,std::string &Error)
{
  std::string ParamPath;
  if (!FindParamJson(StagePath,ParamPath))
  {
    Error="sce_sys/param.json not found after extraction";
    return NORMALIZE_ERROR;
  }

  if (!ReadTitleId(ParamPath,TitleId,Error))
    return NORMALIZE_ERROR;

  FinalPath=JoinPath(Cfg.extract_location,TitleId+"-app");
  std::string ExistingRoot=JoinPath(StagePath,TitleId+"-app");
  std::string ParamRoot=DirName(DirName(ParamPath));

  if (!MkdirAll(Cfg.extract_location))
  {
    Error="failed to create "+Cfg.extract_location;
    return NORMALIZE_ERROR;
  }

  if (PathExists(FinalPath))
    return NORMALIZE_SKIPPED;

  if (PathExists(ExistingRoot))
    return MovePath(ExistingRoot,FinalPath,Error) ? NORMALIZE_INSTALLED:NORMALIZE_ERROR;

  if (ParamRoot!=StagePath)
    return MovePath(ParamRoot,FinalPath,Error) ? NORMALIZE_INSTALLED:NORMALIZE_ERROR;

  if (MoveDirectoryContents(StagePath,FinalPath,Error))
    return NORMALIZE_INSTALLED;
  // FinalPath did not exist before (checked above), so it was created by this
  // run; remove the half-moved copy so the next run does not treat it as
  // already installed.
  std::string CleanupError;
  RemoveTree(FinalPath,CleanupError);
  return NORMALIZE_ERROR;
}

static std::string GetArchiveStem(const std::string &Name)
{
  std::string Stem=Name;
  std::string Lower=ToLowerAscii(Name);

  if (EndsWithNoCase(Lower,".7z.001"))
  {
    Stem.erase(Stem.size()-7);
    Lower.erase(Lower.size()-7);
  }
  else if (EndsWithNoCase(Lower,".7z"))
  {
    Stem.erase(Stem.size()-3);
    Lower.erase(Lower.size()-3);
  }
  else if (EndsWithNoCase(Lower,".zip"))
  {
    Stem.erase(Stem.size()-4);
    Lower.erase(Lower.size()-4);
  }
  else if (EndsWithNoCase(Stem,".rar"))
  {
    Stem.erase(Stem.size()-4);
    Lower.erase(Lower.size()-4);
  }
  else if (Lower.size()>4 && Lower[Lower.size()-4]=='.' &&
           Lower[Lower.size()-3]=='r' &&
           std::isdigit((unsigned char)Lower[Lower.size()-2]) &&
           std::isdigit((unsigned char)Lower[Lower.size()-1]))
  {
    Stem.erase(Stem.size()-4);
    Lower.erase(Lower.size()-4);
  }

  size_t PartPos=Lower.rfind(".part");
  if (PartPos!=std::string::npos && PartPos+5<Lower.size())
  {
    bool PartNumber=true;
    for (size_t I=PartPos+5;I<Lower.size();I++)
      if (!std::isdigit((unsigned char)Lower[I]))
      {
        PartNumber=false;
        break;
      }
    if (PartNumber)
      Stem.erase(PartPos);
  }

  return Stem;
}

static bool ApplySidecarConfigForArchive(PayloadConfig &Cfg,const std::string &ArchivePath,
                                         std::string &SidecarConfigPath,std::string &Error)
{
  std::string Path=JoinPath(DirName(ArchivePath),GetArchiveStem(BaseName(ArchivePath))+".ini");
  if (!ConfigLooksValid(Path))
  {
    std::string TitleId;
    if (!FindTitleIdInText(ArchivePath,TitleId))
      return true;

    Path=JoinPath(DirName(ArchivePath),TitleId+".ini");
    if (!ConfigLooksValid(Path))
    {
      Path=SelectNamedConfigPath(TitleId+".ini");
      if (Path.empty())
        return true;
    }
  }

  if (!ApplyConfigFile(Cfg,Path,false,Error))
    return false;

  SidecarConfigPath=Path;
  return true;
}

static bool IsArchivePartName(const std::string &Name,const std::string &Stem)
{
  std::string LowerName=ToLowerAscii(Name);
  std::string LowerStem=ToLowerAscii(Stem);

  if (LowerName==LowerStem+".rar")
    return true;

  if (LowerName.find(LowerStem+".part")==0 && EndsWithNoCase(LowerName,".rar"))
  {
    size_t DigitsStart=LowerStem.size()+5;
    size_t DigitsEnd=LowerName.size()-4;
    if (DigitsStart<DigitsEnd)
    {
      for (size_t I=DigitsStart;I<DigitsEnd;I++)
        if (!std::isdigit((unsigned char)LowerName[I]))
          return false;
      return true;
    }
  }

  if (LowerName.size()==LowerStem.size()+4 && LowerName.compare(0,LowerStem.size(),LowerStem)==0 &&
      LowerName[LowerStem.size()]=='.' && LowerName[LowerStem.size()+1]=='r' &&
      std::isdigit((unsigned char)LowerName[LowerStem.size()+2]) &&
      std::isdigit((unsigned char)LowerName[LowerStem.size()+3]))
    return true;

  return false;
}

static bool IsOldStylePartName(const std::string &Name)
{
  std::string Lower=ToLowerAscii(Name);
  size_t Dot=Lower.find_last_of('.');
  return Dot!=std::string::npos && Lower.size()==Dot+4 && Lower[Dot+1]=='r' &&
         std::isdigit((unsigned char)Lower[Dot+2]) &&
         std::isdigit((unsigned char)Lower[Dot+3]);
}

static bool IsNumberedPartRarName(const std::string &Name)
{
  std::string Lower=ToLowerAscii(Name);
  if (!EndsWithNoCase(Lower,".rar"))
    return false;

  size_t PartPos=Lower.rfind(".part");
  if (PartPos==std::string::npos || PartPos+5>=Lower.size()-4)
    return false;

  for (size_t I=PartPos+5;I<Lower.size()-4;I++)
    if (!std::isdigit((unsigned char)Lower[I]))
      return false;
  return true;
}

static int PartNumberFromName(const std::string &Name)
{
  std::string Lower=ToLowerAscii(Name);
  size_t PartPos=Lower.rfind(".part");
  if (PartPos==std::string::npos)
    return 0;
  return atoi(Lower.c_str()+PartPos+5);
}

static bool Is7zVolumeName(const std::string &Name)
{
  std::string Lower=ToLowerAscii(Name);
  if (Lower.size()<8)
    return false;
  size_t Dot=Lower.size()-4;
  return Lower[Dot]=='.' &&
         std::isdigit((unsigned char)Lower[Dot+1]) &&
         std::isdigit((unsigned char)Lower[Dot+2]) &&
         std::isdigit((unsigned char)Lower[Dot+3]) &&
         EndsWithNoCase(Lower.substr(0,Dot),".7z");
}

static std::string First7zVolumePath(const std::string &ArchivePath)
{
  std::string Name=BaseName(ArchivePath);
  if (!Is7zVolumeName(Name))
    return ArchivePath;
  std::string Prefix=Name.substr(0,Name.size()-3);
  std::string First=JoinPath(DirName(ArchivePath),Prefix+"001");
  return PathExists(First) ? First:ArchivePath;
}

static std::string ArchiveGroupKey(const std::string &ArchivePath)
{
  ArchiveType Type=DetectArchiveType(ArchivePath);
  return std::string(ArchiveTypeName(Type))+":"+ToLowerAscii(DirName(ArchivePath)+"/"+GetArchiveStem(BaseName(ArchivePath)));
}

static std::string PreferredArchiveStart(const std::string &ArchivePath)
{
  if (Is7zVolumeName(BaseName(ArchivePath)))
    return First7zVolumePath(ArchivePath);

  ArchiveType Type=DetectArchiveType(ArchivePath);
  if (Type==ARCHIVE_7Z)
    return First7zVolumePath(ArchivePath);

  std::string Dir=DirName(ArchivePath);
  std::string Name=BaseName(ArchivePath);
  std::string Stem=GetArchiveStem(Name);
  std::string PlainRar=JoinPath(Dir,Stem+".rar");
  std::string Part1=JoinPath(Dir,Stem+".part1.rar");
  std::string Part01=JoinPath(Dir,Stem+".part01.rar");

  if (IsOldStylePartName(Name) && PathExists(PlainRar))
    return PlainRar;

  if (IsNumberedPartRarName(Name))
  {
    if (PathExists(Part1))
      return Part1;
    if (PathExists(Part01))
      return Part01;
    if (PartNumberFromName(Name)!=1)
      return ArchivePath;
  }

  return ArchivePath;
}

static void AddUniqueArchive(std::vector<std::string> &Archives,std::vector<std::string> &Keys,
                             const std::string &ArchivePath)
{
  std::string Preferred=PreferredArchiveStart(ArchivePath);
  std::string Key=ArchiveGroupKey(Preferred);
  for (size_t I=0;I<Keys.size();I++)
    if (Keys[I]==Key)
      return;
  Keys.push_back(Key);
  Archives.push_back(Preferred);
}

static bool BuildArchiveQueue(const PayloadConfig &Cfg,std::vector<std::string> &Archives,std::string &Error)
{
  std::vector<std::string> RawArchives;
  if (!ResolveConfiguredArchivePaths(Cfg,RawArchives,Error))
    return false;

  Archives.clear();
  std::vector<std::string> Keys;
  for (size_t I=0;I<RawArchives.size();I++)
    AddUniqueArchive(Archives,Keys,RawArchives[I]);

  if (Archives.empty())
  {
    Error="no archive selected";
    return false;
  }
  return true;
}

static bool Is7zPartNameForStem(const std::string &Name,const std::string &Stem)
{
  std::string LowerName=ToLowerAscii(Name);
  std::string LowerStem=ToLowerAscii(Stem);
  if (LowerName.find(LowerStem+".7z.")!=0)
    return false;
  if (LowerName.size()!=LowerStem.size()+7)
    return false;
  return std::isdigit((unsigned char)LowerName[LowerStem.size()+4]) &&
         std::isdigit((unsigned char)LowerName[LowerStem.size()+5]) &&
         std::isdigit((unsigned char)LowerName[LowerStem.size()+6]);
}

static void DeleteArchiveFiles(const std::string &ArchivePath,ArchiveType Type)
{
  std::string Dir=DirName(ArchivePath);
  std::string Name=BaseName(ArchivePath);
  std::string Stem=GetArchiveStem(Name);

  if ((Type==ARCHIVE_7Z && !Is7zVolumeName(Name)) || Type==ARCHIVE_ZIP)
  {
    unlink(ArchivePath.c_str());
    return;
  }

  DIR *D=opendir(Dir.c_str());
  if (D==NULL)
    return;

  for (;;)
  {
    struct dirent *Entry=readdir(D);
    if (Entry==NULL)
      break;
    std::string Cur=Entry->d_name;
    if (Cur=="." || Cur=="..")
      continue;
    if ((Type==ARCHIVE_RAR && IsArchivePartName(Cur,Stem)) ||
        (Type==ARCHIVE_7Z && Is7zPartNameForStem(Cur,Stem)))
      unlink(JoinPath(Dir,Cur).c_str());
  }
  closedir(D);
}

static std::string HumanBytes(uint64 Bytes)
{
  static const char *Units[]={"B","KiB","MiB","GiB","TiB"};
  double Value=(double)Bytes;
  int Unit=0;
  while (Value>=1024.0 && Unit<4)
  {
    Value/=1024.0;
    Unit++;
  }
  char Buf[32];
  if (Unit==0)
    snprintf(Buf,sizeof(Buf),"%llu B",(unsigned long long)Bytes);
  else
    snprintf(Buf,sizeof(Buf),"%.2f %s",Value,Units[Unit]);
  return Buf;
}

static std::string HumanDuration(uint64 Ms)
{
  char Buf[32];
  uint64 Sec=Ms/1000;
  if (Sec>=3600)
    snprintf(Buf,sizeof(Buf),"%lluh%02llum%02llus",(unsigned long long)(Sec/3600),
             (unsigned long long)((Sec/60)%60),(unsigned long long)(Sec%60));
  else if (Sec>=60)
    snprintf(Buf,sizeof(Buf),"%llum%02llus",(unsigned long long)(Sec/60),(unsigned long long)(Sec%60));
  else
    snprintf(Buf,sizeof(Buf),"%llu.%llus",(unsigned long long)Sec,(unsigned long long)((Ms%1000)/100));
  return Buf;
}

// ---------------------------------------------------------------------------
// Resume support.
//
// While an archive is extracted, every fully written and fsync'ed file is
// appended to <extract_location>/.unrar-resume.state:
//
//   UNRAR_PS5_RESUME 1
//   archive=<archive path>
//   identity=<type>|<volume>:<size>:<mtime>|...
//   F<TAB><size><TAB><crc32 hex or -><TAB><archive member name>
//
// After a kill/power loss the next run finds the state, checks the identity,
// verifies the listed files in the staging dir (size, optionally CRC32) and
// tells the engines to skip them. A torn last line is ignored; a lost line
// only costs a re-extract of that file.
// ---------------------------------------------------------------------------

#define RESUME_STATE_NAME ".unrar-resume.state"
#define RESUME_MAGIC "UNRAR_PS5_RESUME 1"

extern "C" unsigned long mz_crc32(unsigned long crc,const unsigned char *ptr,size_t buf_len);

struct ResumeEntry
{
  uint64 size;
  uint32 crc;
  bool has_crc;
};

struct ResumeRuntime
{
  bool active_unused;    // see ResumeActiveFlag (atomic, read from engine threads)
  int fd;
  std::string stage;
  std::map<std::string,ResumeEntry> done;  // verified, skip these
  uint64 skipped_files;
  uint64 skipped_bytes;
  uint64 journaled;
  pthread_mutex_t mutex;
  bool sync_failure_logged;
};

static ResumeRuntime Resume={false,-1,"",std::map<std::string,ResumeEntry>(),0,0,0,PTHREAD_MUTEX_INITIALIZER,false};
// The 7-Zip engine calls the resume hooks from its own threads, so the
// "journal is open" flag is atomic.
static std::atomic<bool> ResumeActiveFlag(false);

static std::string ResumeStatePath(const PayloadConfig &Cfg)
{
  return JoinPath(Cfg.extract_location,RESUME_STATE_NAME);
}

static void CollectVolumeSet(const std::string &ArchivePath,ArchiveType Type,std::vector<std::string> &Vols)
{
  Vols.clear();
  std::string Dir=DirName(ArchivePath);
  std::string Name=BaseName(ArchivePath);
  std::string Stem=GetArchiveStem(Name);
  if ((Type==ARCHIVE_7Z && !Is7zVolumeName(Name)) || Type==ARCHIVE_ZIP || Type==ARCHIVE_UNKNOWN)
  {
    Vols.push_back(Name);
    return;
  }
  DIR *D=opendir(Dir.c_str());
  if (D!=NULL)
  {
    for (;;)
    {
      struct dirent *Entry=readdir(D);
      if (Entry==NULL)
        break;
      std::string Cur=Entry->d_name;
      if (Cur=="." || Cur=="..")
        continue;
      if ((Type==ARCHIVE_RAR && IsArchivePartName(Cur,Stem)) ||
          (Type==ARCHIVE_7Z && Is7zPartNameForStem(Cur,Stem)))
        Vols.push_back(Cur);
    }
    closedir(D);
  }
  if (Vols.empty())
    Vols.push_back(Name);
  std::sort(Vols.begin(),Vols.end());
}

static std::string ArchiveIdentity(const std::string &ArchivePath,ArchiveType Type)
{
  std::vector<std::string> Vols;
  CollectVolumeSet(ArchivePath,Type,Vols);
  std::string Dir=DirName(ArchivePath);
  std::string Id=ArchiveTypeName(Type);
  for (size_t I=0;I<Vols.size();I++)
  {
    struct stat St;
    char Buf[96];
    if (stat(JoinPath(Dir,Vols[I]).c_str(),&St)==0)
      snprintf(Buf,sizeof(Buf),":%llu:%lld",(unsigned long long)St.st_size,(long long)St.st_mtime);
    else
      snprintf(Buf,sizeof(Buf),":missing");
    Id+="|"+Vols[I]+Buf;
  }
  return Id;
}

static void SplitBar(const std::string &S,std::vector<std::string> &Out)
{
  Out.clear();
  size_t Start=0;
  for (;;)
  {
    size_t End=S.find('|',Start);
    Out.push_back(S.substr(Start,End==std::string::npos ? std::string::npos:End-Start));
    if (End==std::string::npos)
      break;
    Start=End+1;
  }
}

// Same type and every volume recorded before still has the same size+mtime.
// Volumes that appeared since (e.g. a missing part copied later) are allowed.
static bool IdentityCompatible(const std::string &Old,const std::string &New)
{
  if (Old==New)
    return true;
  std::vector<std::string> A,B;
  SplitBar(Old,A);
  SplitBar(New,B);
  if (A.empty() || B.empty() || A[0]!=B[0])
    return false;
  for (size_t I=1;I<A.size();I++)
  {
    if (A[I].size()>8 && A[I].compare(A[I].size()-8,8,":missing")==0)
      continue;
    if (std::find(B.begin()+1,B.end(),A[I])==B.end())
      return false;
  }
  return true;
}

struct ResumeStateFile
{
  bool valid;
  std::string archive;
  std::string identity;
  std::vector<std::pair<std::string,ResumeEntry> > entries;
};

static bool LoadResumeState(const std::string &Path,ResumeStateFile &S)
{
  S.valid=false;
  S.archive.clear();
  S.identity.clear();
  S.entries.clear();
  int Fd=open(Path.c_str(),O_RDONLY);
  if (Fd<0)
    return false;
  std::string Data;
  char Buf[65536];
  for (;;)
  {
    ssize_t N=read(Fd,Buf,sizeof(Buf));
    if (N<=0)
      break;
    Data.append(Buf,(size_t)N);
    if (Data.size()>(64u<<20))
      break;
  }
  close(Fd);

  size_t Pos=0;
  int LineNo=0;
  while (Pos<Data.size())
  {
    size_t End=Data.find('\n',Pos);
    if (End==std::string::npos)
      break; // torn last line: ignore
    std::string Line=Data.substr(Pos,End-Pos);
    Pos=End+1;
    LineNo++;
    if (LineNo==1)
    {
      if (Line!=RESUME_MAGIC)
        return false;
      continue;
    }
    if (Line.compare(0,8,"archive=")==0)
      S.archive=Line.substr(8);
    else if (Line.compare(0,9,"identity=")==0)
      S.identity=Line.substr(9);
    else if (Line.size()>2 && Line[0]=='F' && Line[1]=='\t')
    {
      size_t T1=Line.find('\t',2);
      size_t T2=T1==std::string::npos ? std::string::npos:Line.find('\t',T1+1);
      if (T2==std::string::npos)
        continue;
      ResumeEntry E;
      E.size=strtoull(Line.substr(2,T1-2).c_str(),NULL,10);
      std::string CrcStr=Line.substr(T1+1,T2-T1-1);
      E.has_crc=CrcStr!="-";
      E.crc=E.has_crc ? (uint32)strtoul(CrcStr.c_str(),NULL,16):0;
      std::string Name=Line.substr(T2+1);
      if (!Name.empty())
        S.entries.push_back(std::make_pair(Name,E));
    }
  }
  S.valid=LineNo>=1 && !S.archive.empty() && !S.identity.empty();
  return S.valid;
}

static bool SafeRelPath(const std::string &Rel)
{
  if (Rel.empty() || Rel[0]=='/')
    return false;
  size_t Start=0;
  while (Start<=Rel.size())
  {
    size_t End=Rel.find('/',Start);
    if (End==std::string::npos)
      End=Rel.size();
    std::string Part=Rel.substr(Start,End-Start);
    if (Part=="..")
      return false;
    Start=End+1;
  }
  return true;
}

static bool FileCrc32(const std::string &Path,uint32 &Crc)
{
  int Fd=open(Path.c_str(),O_RDONLY);
  if (Fd<0)
    return false;
  std::vector<unsigned char> Buf(1<<20);
  unsigned long C=0;
  for (;;)
  {
    ssize_t N=read(Fd,&Buf[0],Buf.size());
    if (N<0)
    {
      close(Fd);
      return false;
    }
    if (N==0)
      break;
    C=mz_crc32(C,&Buf[0],(size_t)N);
  }
  close(Fd);
  Crc=(uint32)C;
  return true;
}

static void ResumeDeactivate()
{
  pthread_mutex_lock(&Resume.mutex);
  if (Resume.fd>=0)
    close(Resume.fd);
  Resume.fd=-1;
  ResumeActiveFlag=false;
  Resume.done.clear();
  pthread_mutex_unlock(&Resume.mutex);
}

static bool WriteResumeHeader(const std::string &StatePath,const std::string &ArchivePath,
                              const std::string &Identity,
                              const std::vector<std::pair<std::string,ResumeEntry> > &Keep)
{
  std::string Tmp=StatePath+".tmp";
  int Fd=open(Tmp.c_str(),O_WRONLY|O_CREAT|O_TRUNC,0666);
  if (Fd<0)
    return false;
  std::string Data=std::string(RESUME_MAGIC)+"\narchive="+ArchivePath+"\nidentity="+Identity+"\n";
  for (size_t I=0;I<Keep.size();I++)
  {
    char Buf[64];
    if (Keep[I].second.has_crc)
      snprintf(Buf,sizeof(Buf),"F\t%llu\t%08x\t",(unsigned long long)Keep[I].second.size,Keep[I].second.crc);
    else
      snprintf(Buf,sizeof(Buf),"F\t%llu\t-\t",(unsigned long long)Keep[I].second.size);
    Data+=Buf+Keep[I].first+"\n";
  }
  bool Ok=write(Fd,Data.data(),Data.size())==(ssize_t)Data.size();
  Ok=fsync(Fd)==0 && Ok;
  close(Fd);
  if (!Ok || rename(Tmp.c_str(),StatePath.c_str())!=0)
  {
    unlink(Tmp.c_str());
    return false;
  }
  // Make the rename itself durable (power loss right after it).
  int DirFd=open(DirName(StatePath).c_str(),O_RDONLY);
  if (DirFd>=0)
  {
    fsync(DirFd);
    close(DirFd);
  }
  return true;
}

bool Ps5ResumeActive()
{
  return ResumeActiveFlag.load();
}

bool Ps5ResumeShouldSkip(const std::string &RelPath)
{
  if (!ResumeActiveFlag.load())
    return false;
  pthread_mutex_lock(&Resume.mutex);
  bool Skip=Resume.done.find(RelPath)!=Resume.done.end();
  pthread_mutex_unlock(&Resume.mutex);
  return Skip;
}

void Ps5ResumeFileDone(const std::string &RelPath,const std::string &AbsPath,uint64_t Size,uint32_t Crc,bool HasCrc)
{
  (void)AbsPath;
  if (!ResumeActiveFlag.load() || RelPath.empty())
    return;
  if (RelPath.find('\n')!=std::string::npos || RelPath.find('\t')!=std::string::npos ||
      RelPath.find('\r')!=std::string::npos)
    return; // cannot be journaled; will simply be re-extracted next time
  char Buf[64];
  if (HasCrc)
    snprintf(Buf,sizeof(Buf),"F\t%llu\t%08x\t",(unsigned long long)Size,(unsigned)Crc);
  else
    snprintf(Buf,sizeof(Buf),"F\t%llu\t-\t",(unsigned long long)Size);
  std::string Line=Buf+RelPath+"\n";
  pthread_mutex_lock(&Resume.mutex);
  if (Resume.fd>=0)
  {
    ssize_t Put=write(Resume.fd,Line.data(),Line.size());
    if (Put==(ssize_t)Line.size())
    {
      fsync(Resume.fd);
      Resume.journaled++;
    }
    else
    {
      // Short/failed write (e.g. state file system full): terminate the torn
      // line and stop journaling for this run so later lines cannot be glued
      // onto it. Files extracted from now on are simply not resumable.
      int Err=errno;
      if (Put>0)
        (void)!write(Resume.fd,"\n",1);
      close(Resume.fd);
      Resume.fd=-1;
      LogLine("resume journal_write_failed errno=%d action=stop_journaling",Err);
    }
  }
  pthread_mutex_unlock(&Resume.mutex);
}

void Ps5ResumeSyncFailed(const std::string &RelPath,int Errno)
{
  pthread_mutex_lock(&Resume.mutex);
  bool Log=!Resume.sync_failure_logged;
  Resume.sync_failure_logged=true;
  pthread_mutex_unlock(&Resume.mutex);
  if (Log)
    LogLine("resume fsync_failed errno=%d file=\"%s\" action=not_journaled (files that cannot be fsynced are re-extracted after an interruption)",
            Errno,RelPath.c_str());
}

// RAR engine hooks (called from extract.cpp).
bool Ps5RarResumeSkip(const std::wstring &ArcFileName)
{
  if (!ResumeActiveFlag.load())
    return false;
  std::string Name;
  WideToChar(ArcFileName,Name);
  return Ps5ResumeShouldSkip(Name);
}

void Ps5RarResumeFileDone(const std::wstring &ArcFileName,const std::wstring &DestFileName,int64 UnpSize,
                          uint CRC32,bool HasCRC)
{
  if (!ResumeActiveFlag.load())
    return;
  std::string Name,Dest;
  WideToChar(ArcFileName,Name);
  WideToChar(DestFileName,Dest);
  // UnRAR has closed the file; flush it to disk before journaling it.
  int Fd=open(Dest.c_str(),O_RDONLY);
  if (Fd<0)
    return;
  bool Synced=fsync(Fd)==0;
  int SyncErr=errno;
  struct stat St;
  bool HaveSize=fstat(Fd,&St)==0;
  close(Fd);
  if (!Synced)
  {
    Ps5ResumeSyncFailed(Name,SyncErr);
    return;
  }
  // Journal the size actually on disk (the header size is not stored for
  // RAR5 "unknown size" entries); UnRAR has already verified the CRC.
  (void)UnpSize;
  if (HaveSize)
    Ps5ResumeFileDone(Name,Dest,(uint64)St.st_size,CRC32,HasCRC);
}

struct ResumePlan
{
  bool resumed;
  uint64 skipped_files;
  uint64 skipped_bytes;
  uint64 rejected_files;
};

// Prepares the staging dir + state for an extract run. Returns false only on
// fatal staging errors (Error set).
static bool PrepareResume(const PayloadConfig &Cfg,const std::string &ArchivePath,ArchiveType Type,
                          const std::string &StagePath,const Ps5ArchiveInfo &Info,ResumePlan &Plan,
                          std::string &Error)
{
  Plan.resumed=false;
  Plan.skipped_files=0;
  Plan.skipped_bytes=0;
  Plan.rejected_files=0;
  ResumeDeactivate();
  Resume.skipped_files=0;
  Resume.skipped_bytes=0;
  Resume.journaled=0;
  std::string StatePath=ResumeStatePath(Cfg);

  if (!Cfg.resume)
  {
    unlink(StatePath.c_str());
    if (!RemoveTree(StagePath,Error))
      return false;
    if (!MkdirAll(StagePath))
    {
      Error="failed to create staging directory";
      return false;
    }
    return true;
  }

  std::string Identity=ArchiveIdentity(ArchivePath,Type);
  ResumeStateFile S;
  bool Have=LoadResumeState(StatePath,S);
  const char *StaleReason=NULL;
  struct stat St;
  bool StageExists=stat(StagePath.c_str(),&St)==0 && S_ISDIR(St.st_mode);
  if (!Have)
  {
    struct stat Sx;
    if (stat(StatePath.c_str(),&Sx)==0)
      StaleReason="unreadable_state";
  }
  else if (S.archive!=ArchivePath &&
           !(S.identity==Identity && BaseName(S.archive)==BaseName(ArchivePath)))
    StaleReason="different_archive"; // same name+volumes at a new mount point is accepted
  else if (!IdentityCompatible(S.identity,Identity))
    StaleReason="archive_changed";
  else if (!StageExists)
    StaleReason="staging_missing";

  std::vector<std::pair<std::string,ResumeEntry> > Keep;
  if (Have && StaleReason==NULL)
  {
    std::map<std::string,size_t> Seen;
    for (size_t I=0;I<S.entries.size();I++)
    {
      const std::string &Name=S.entries[I].first;
      const ResumeEntry &E=S.entries[I].second;
      if (Seen.count(Name))
        continue;
      Seen[Name]=I;
      // A path stored more than once in the archive is always re-extracted:
      // skipping it could leave an earlier copy instead of the last one.
      bool Ok=SafeRelPath(Name) && Info.dup_names.find(Name)==Info.dup_names.end();
      std::string Full=JoinPath(StagePath,Name);
      struct stat Fs;
      if (Ok)
        Ok=stat(Full.c_str(),&Fs)==0 && S_ISREG(Fs.st_mode) && (uint64)Fs.st_size==E.size;
      if (Ok && Cfg.resume_verify && E.has_crc)
      {
        uint32 Crc=0;
        Ok=FileCrc32(Full,Crc) && Crc==E.crc;
      }
      if (!Ok)
      {
        Plan.rejected_files++;
        continue;
      }
      Keep.push_back(S.entries[I]);
      Resume.done[Name]=E;
      Plan.skipped_files++;
      Plan.skipped_bytes+=E.size;
    }
    Plan.resumed=true;
    LogLine("resume archive=%s state=found action=resume skipped_files=%llu skipped_bytes=%llu skipped=\"%s\" rejected_files=%llu journal_entries=%llu verify=%s state_path=%s duplicate_names=%llu",
            ArchivePath.c_str(),(unsigned long long)Plan.skipped_files,
            (unsigned long long)Plan.skipped_bytes,HumanBytes(Plan.skipped_bytes).c_str(),
            (unsigned long long)Plan.rejected_files,(unsigned long long)S.entries.size(),
            Cfg.resume_verify ? "crc32":"size",StatePath.c_str(),(unsigned long long)Info.dup_names.size());
    Notify("Resume: %s | %llu file(s), %s already done",BaseName(ArchivePath).c_str(),
           (unsigned long long)Plan.skipped_files,HumanBytes(Plan.skipped_bytes).c_str());
  }
  else
  {
    if (StaleReason!=NULL)
      LogLine("resume archive=%s state=stale reason=%s previous_archive=%s action=discard skipped_files=0 skipped_bytes=0",
              ArchivePath.c_str(),StaleReason,S.archive.empty() ? "unknown":S.archive.c_str());
    else
      LogLine("resume archive=%s state=none action=fresh skipped_files=0 skipped_bytes=0",ArchivePath.c_str());
    unlink(StatePath.c_str());
    Resume.done.clear();
    if (!RemoveTree(StagePath,Error))
      return false;
  }
  if (!MkdirAll(StagePath))
  {
    Error="failed to create staging directory";
    return false;
  }
  // Rewrite the state (compacted: only verified entries) and open it for append.
  if (!WriteResumeHeader(StatePath,ArchivePath,Identity,Keep))
  {
    LogLine("resume archive=%s state=write_failed errno=%d action=continue_without_resume",ArchivePath.c_str(),errno);
    Resume.done.clear();
    return true;
  }
  Resume.fd=open(StatePath.c_str(),O_WRONLY|O_APPEND);
  Resume.stage=StagePath;
  Resume.skipped_files=Plan.skipped_files;
  Resume.skipped_bytes=Plan.skipped_bytes;
  Resume.sync_failure_logged=false;
  ResumeActiveFlag=Resume.fd>=0;
  return true;
}

static bool ResumableError(Ps5Error E)
{
  switch(E)
  {
    case PS5E_NO_SPACE:
    case PS5E_WRITE:
    case PS5E_CREATE:
    case PS5E_READ:
    case PS5E_MISSING_VOLUME:
    case PS5E_NO_MEMORY:
    case PS5E_UNKNOWN:
      return true;
    default:
      return false;
  }
}

static void FinishResumeSuccess(const PayloadConfig &Cfg)
{
  ResumeDeactivate();
  unlink(ResumeStatePath(Cfg).c_str());
}

static uint64 TreeSize(const std::string &Path,int Depth=0)
{
  struct stat St;
  if (Depth>64 || lstat(Path.c_str(),&St)!=0)
    return 0;
  if (S_ISREG(St.st_mode))
    return (uint64)St.st_size;
  if (!S_ISDIR(St.st_mode))
    return 0;
  uint64 Total=0;
  DIR *Dir=opendir(Path.c_str());
  if (Dir==NULL)
    return 0;
  for (;;)
  {
    struct dirent *Entry=readdir(Dir);
    if (Entry==NULL)
      break;
    std::string Name=Entry->d_name;
    if (Name=="." || Name=="..")
      continue;
    Total+=TreeSize(JoinPath(Path,Name),Depth+1);
  }
  closedir(Dir);
  return Total;
}

// Required free space for extraction: unpacked size plus 1% and 64 MiB
// for filesystem overhead (block rounding, directories, metadata).
static uint64 RequiredSpace(uint64 Unpacked)
{
  // Saturating: a crafted header with a huge size must not wrap to a small
  // value and pass the check.
  return Ps5SatAdd(Ps5SatAdd(Unpacked,Unpacked/100),(uint64)64<<20);
}

static bool QueryFreeSpace(const std::string &Path,uint64 &Available,int &Err)
{
  struct statvfs Vfs;
  memset(&Vfs,0,sizeof(Vfs));
  if (statvfs(Path.c_str(),&Vfs)!=0)
  {
    Err=errno;
    return false;
  }
  uint64 Block=Vfs.f_frsize!=0 ? (uint64)Vfs.f_frsize:(uint64)Vfs.f_bsize;
  uint64 Avail=(uint64)Vfs.f_bavail;
  // FreeBSD keeps f_bavail signed internally (root reserve can make it
  // negative); a negative value cast to unsigned must not look like "huge".
  if (Vfs.f_blocks!=0 && Avail>(uint64)Vfs.f_blocks)
    Avail=0;
  Available=(Block!=0 && Avail>UINT64_MAX/Block) ? UINT64_MAX:Avail*Block;
#ifdef PS5_HOST_TEST
  const char *Fake=getenv("PS5_TEST_FREE_BYTES");
  if (Fake!=NULL && *Fake!=0)
    Available=strtoull(Fake,NULL,10);
#endif
  Err=0;
  return true;
}

static bool GetArchiveInfo(ArchiveType Type,const std::string &ArchivePath,const std::string &Password,
                           Ps5ArchiveInfo &Info)
{
  switch(Type)
  {
    case ARCHIVE_RAR: return GetRarInfo(ArchivePath,Password,Info);
    case ARCHIVE_7Z: return Get7zInfo(ArchivePath,Password,Info);
    case ARCHIVE_ZIP: return GetZipInfo(ArchivePath,Info);
    default: Info=Ps5ArchiveInfo(); return false;
  }
}

static Ps5ArchiveResult RunArchiveEngine(ArchiveType Type,const PayloadConfig &Cfg,
                                         const std::string &ArchivePath,const std::string &DestPath)
{
  if (Type==ARCHIVE_RAR)
    return RunUnrarExtract(ArchivePath,DestPath,Cfg.archive_password,Cfg.threads,Cfg.test_only);
  if (Type==ARCHIVE_7Z)
    return Run7zExtract(ArchivePath,DestPath,Cfg.archive_password,Cfg.threads,Cfg.test_only);
  return RunZipExtract(ArchivePath,DestPath,Cfg.test_only);
}

struct ArchiveSummary
{
  std::string archive_path;
  ArchiveType type;
  bool test;
  std::string result;     // installed | skipped | test_ok | failed
  std::string error_name; // none, ERAR_* or payload error
  int code;
  std::string reason;
  std::string failed_file;
  uint64 start_ms;
  bool unpacked_known;
  uint64 unpacked;
  std::string final_path;
};

static void EmitSummary(const ArchiveSummary &S)
{
  uint64 ElapsedMs=NowMs()-S.start_ms;
  std::string Name=BaseName(S.archive_path);
  std::string Elapsed=HumanDuration(ElapsedMs);
  std::string Size=S.unpacked_known ? HumanBytes(S.unpacked):std::string("unknown");
  char SizeBytes[32];
  if (S.unpacked_known)
    snprintf(SizeBytes,sizeof(SizeBytes),"%llu",(unsigned long long)S.unpacked);
  else
    snprintf(SizeBytes,sizeof(SizeBytes),"unknown");

  bool Failed=S.result=="failed";
  LogLine("summary archive=%s archive_type=%s mode=%s result=%s error=%s code=%d elapsed_ms=%llu elapsed=%s unpacked_bytes=%s unpacked=\"%s\" final_path=%s%s%s%s%s%s%s",
          S.archive_path.c_str(),ArchiveTypeName(S.type),S.test ? "test":"extract",
          S.result.c_str(),S.error_name.c_str(),S.code,(unsigned long long)ElapsedMs,Elapsed.c_str(),
          SizeBytes,Size.c_str(),S.final_path.empty() ? "none":S.final_path.c_str(),
          Failed ? " reason=\"":"",Failed ? S.reason.c_str():"",Failed ? "\"":"",
          S.failed_file.empty() ? "":" failed_file=\"",S.failed_file.c_str(),
          S.failed_file.empty() ? "":"\"");

  if (S.result=="installed")
    Notify("Archive done: %s installed | %s | %s | %s",Name.c_str(),Elapsed.c_str(),Size.c_str(),
           S.final_path.c_str());
  else if (S.result=="test_ok")
    Notify("Archive test OK: %s | %s | %s verified",Name.c_str(),Elapsed.c_str(),Size.c_str());
  else if (S.result=="skipped")
    Notify("Archive skipped: %s | %s",Name.c_str(),S.reason.c_str());
  else
    Notify("Archive %s: %s | %s [%s]%s%s | %s",S.test ? "test FAILED":"FAILED",Name.c_str(),
           S.reason.c_str(),S.error_name.c_str(),
           S.failed_file.empty() ? "":" | file: ",S.failed_file.c_str(),Elapsed.c_str());
}

static void LogEngineResult(const char *Tag,const std::string &ArchivePath,ArchiveType Type,
                            const Ps5ArchiveResult &R,uint64 ElapsedMs)
{
  LogLine("%s archive=%s archive_type=%s code=%d reason=%s error=%s erar=%d elapsed_ms=%llu processed_bytes=%llu%s%s%s%s%s",
          Tag,ArchivePath.c_str(),ArchiveTypeName(Type),R.code,R.reason.c_str(),
          Ps5ErrorName(R.error),Ps5ErrorErar(R.error),(unsigned long long)ElapsedMs,
          (unsigned long long)R.processed_bytes,
          R.encrypted ? " encrypted=1":"",
          R.failed_file.empty() ? "":" failed_file=",R.failed_file.c_str(),
          R.missing_volume.empty() ? "":" missing_volume=",R.missing_volume.c_str());
}

static void CleanupStage(const PayloadConfig &Cfg,const std::string &StagePath,const char *Why)
{
  if (!Cfg.cleanup_on_error)
  {
    LogLine("cleanup stage_path=%s result=kept reason=%s cleanup_on_error=0",StagePath.c_str(),Why);
    return;
  }
  std::string Error;
  if (RemoveTree(StagePath,Error))
    LogLine("cleanup stage_path=%s result=ok reason=%s",StagePath.c_str(),Why);
  else
    LogLine("cleanup stage_path=%s result=fail reason=%s error=%s",StagePath.c_str(),Why,Error.c_str());
}

// Failure cleanup with resume awareness:
//  - resume=1 and a resumable error (I/O, space, missing volume, kill-like
//    aborts): keep staging + state so the next run continues.
//  - otherwise cleanup_on_error decides (1=remove staging + state, 0=keep).
static void CleanupAfterFailure(const PayloadConfig &Cfg,const std::string &StagePath,const char *Why,
                                Ps5Error E)
{
  bool Active=ResumeActiveFlag.load();
  ResumeDeactivate();
  if (Cfg.resume && Active && ResumableError(E))
  {
    LogLine("cleanup stage_path=%s result=kept reason=resumable error=%s why=%s state_path=%s",
            StagePath.c_str(),Ps5ErrorName(E),Why,ResumeStatePath(Cfg).c_str());
    return;
  }
  if (Cfg.cleanup_on_error)
    unlink(ResumeStatePath(Cfg).c_str());
  CleanupStage(Cfg,StagePath,Why);
}

static bool PathIsInside(const std::string &Path,const std::string &Dir)
{
  if (Dir.empty())
    return false;
  std::string Prefix=Dir[Dir.size()-1]=='/' ? Dir:Dir+"/";
  return Path.compare(0,Prefix.size(),Prefix)==0;
}

// An interrupted extraction whose app got installed meanwhile (other tool,
// other archive) would otherwise keep its staging dir until another archive
// is extracted.
static void DiscardResumeForInstalled(const PayloadConfig &Cfg,const std::string &ArchivePath,
                                      const std::string &StagePath)
{
  ResumeStateFile S;
  if (!Cfg.resume || !LoadResumeState(ResumeStatePath(Cfg),S) || S.archive!=ArchivePath)
    return;
  std::string Error;
  unlink(ResumeStatePath(Cfg).c_str());
  RemoveTree(StagePath,Error);
  LogLine("resume archive=%s state=stale reason=already_installed action=discard skipped_files=0 skipped_bytes=0",
          ArchivePath.c_str());
}

static int ExtractArchiveInner(const PayloadConfig &Cfg,const std::string &ArchivePath,
                               const std::string &SidecarConfigPath,size_t Index,size_t Total,
                               bool AutoMode,bool &Installed,ArchiveSummary &Sum)
{
  std::string Error;
  Installed=false;
  std::string StagePath=JoinPath(Cfg.extract_location,STAGING_DIR_NAME);
  ArchiveType Type=DetectArchiveType(ArchivePath);
  Sum.type=Type;
  ProgressLabel=Cfg.test_only ? "testing":"extraction";
  Ps5StatusBeginArchive(ArchivePath,ArchiveTypeName(Type),Cfg.test_only);
  if (Type==ARCHIVE_UNKNOWN)
  {
    LogLine("archive_error archive=%s reason=unsupported_archive_type",ArchivePath.c_str());
    Sum.result="failed";
    Sum.error_name=Ps5ErrorName(PS5E_UNKNOWN_FORMAT);
    Sum.reason="unsupported archive type";
    Sum.code=RARX_USERERROR;
    return RARX_USERERROR;
  }

  Notify("Archive: %s %u/%u %s",Cfg.test_only ? "testing":"starting",(unsigned)(Index+1),
         (unsigned)Total,BaseName(ArchivePath).c_str());
  LogLine("start archive=%s archive_type=%s config=%s sidecar_config=%s archive_location=%s extract_location=%s stage_path=%s delete_after=%u threads=%u nice=%d cpu_mask=0x%llx progress=%d test_only=%u space_check=%u cleanup_on_error=%u resume=%u resume_verify=%u",
          ArchivePath.c_str(),ArchiveTypeName(Type),Cfg.config_path.c_str(),
          SidecarConfigPath.empty() ? "none":SidecarConfigPath.c_str(),
          Cfg.archive_location.c_str(),Cfg.extract_location.c_str(),StagePath.c_str(),
          Cfg.delete_after ? 1:0,Cfg.threads,Cfg.nice,
          (unsigned long long)Cfg.cpu_mask,Cfg.progress,Cfg.test_only ? 1:0,
          Cfg.space_check ? 1:0,Cfg.cleanup_on_error ? 1:0,Cfg.resume ? 1:0,Cfg.resume_verify ? 1:0);
  LastNotifiedProgress=-10;

  if (!Cfg.test_only)
  {
    std::string ExistingTitleId;
    std::string ExistingFinalPath;
    if (ShouldSkipExistingInstallBeforeExtract(Cfg,ArchivePath,ExistingTitleId,ExistingFinalPath))
    {
      LogLine("skip archive=%s archive_type=%s title_id=%s final_path=%s reason=already_installed_precheck",
              ArchivePath.c_str(),ArchiveTypeName(Type),ExistingTitleId.c_str(),ExistingFinalPath.c_str());
      DiscardResumeForInstalled(Cfg,ArchivePath,StagePath);
      Sum.result="skipped";
      Sum.reason=ExistingTitleId+" already installed";
      Sum.final_path=ExistingFinalPath;
      Sum.code=RARX_SUCCESS;
      return RARX_SUCCESS;
    }

    if (PathIsInside(ArchivePath,StagePath))
    {
      LogLine("archive_error archive=%s reason=archive_inside_staging_dir stage_path=%s",
              ArchivePath.c_str(),StagePath.c_str());
      Sum.result="failed";
      Sum.error_name="BAD_CONFIG";
      Sum.reason="archive is inside the staging directory";
      Sum.code=RARX_USERERROR;
      return RARX_USERERROR;
    }
  }

  // Header-only pass: unpacked size, missing volumes, missing password.
  Ps5StatusPhase("reading_headers");
  uint64 InfoStart=NowMs();
  Ps5ArchiveInfo Info;
  bool InfoOk=GetArchiveInfo(Type,ArchivePath,Cfg.archive_password,Info);
  LogLine("archive_info archive=%s archive_type=%s result=%s unpacked_bytes=%llu files=%llu has_param_json=%u error=%s reason=%s elapsed_ms=%llu%s%s",
          ArchivePath.c_str(),ArchiveTypeName(Type),InfoOk ? "ok":"fail",
          (unsigned long long)Info.unpacked_bytes,(unsigned long long)Info.files,
          Info.has_param_json ? 1:0,Ps5ErrorName(Info.open.error),Info.open.reason.c_str(),
          (unsigned long long)(NowMs()-InfoStart),
          Info.open.missing_volume.empty() ? "":" missing_volume=",Info.open.missing_volume.c_str());
  if (InfoOk)
  {
    Sum.unpacked_known=true;
    Sum.unpacked=Info.unpacked_bytes;
  }
  bool SizeKnown=InfoOk && !Info.size_unknown && Info.unpacked_bytes>0;
  Ps5StatusTotals(Info.unpacked_bytes,SizeKnown,0);
  if (!InfoOk && (Info.open.error==PS5E_MISSING_VOLUME || Info.open.error==PS5E_MISSING_PASSWORD))
  {
    // Definite errors: fail before writing anything.
    LogEngineResult(Cfg.test_only ? "test_result":"extract_result",ArchivePath,Type,Info.open,0);
    Sum.result="failed";
    Sum.error_name=Ps5ErrorName(Info.open.error);
    Sum.reason=Info.open.reason;
    if (!Info.open.missing_volume.empty())
      Sum.reason+=": "+BaseName(Info.open.missing_volume);
    Sum.code=Info.open.code;
    return Info.open.code;
  }

  if (Type==ARCHIVE_ZIP && AutoMode && InfoOk && !Info.has_param_json)
  {
    LogLine("skip archive=%s archive_type=zip reason=zip_without_sce_sys_param_json",ArchivePath.c_str());
    Sum.result="skipped";
    Sum.reason="ZIP is not a PS5 app (no sce_sys/param.json)";
    Sum.code=RARX_SUCCESS;
    return RARX_SUCCESS;
  }

  if (Cfg.test_only)
  {
    Ps5StatusPhase("testing");
    uint64 TestStart=NowMs();
    Ps5ArchiveResult R=RunArchiveEngine(Type,Cfg,ArchivePath,"");
    LogEngineResult("test_result",ArchivePath,Type,R,NowMs()-TestStart);
    Sum.code=R.code;
    Sum.error_name=Ps5ErrorName(R.error);
    Sum.failed_file=R.failed_file;
    if (R.error==PS5E_NONE)
    {
      Ps5UnrarProgress(100);
      Sum.result="test_ok";
      Sum.reason="all files verified";
      if (!Sum.unpacked_known && R.processed_bytes>0)
      {
        Sum.unpacked_known=true;
        Sum.unpacked=R.processed_bytes;
      }
      return R.code;
    }
    Sum.result="failed";
    Sum.reason=R.reason;
    if (!R.missing_volume.empty())
      Sum.reason+=": "+BaseName(R.missing_volume);
    return R.code;
  }

  ResumePlan Plan;
  if (!PrepareResume(Cfg,ArchivePath,Type,StagePath,Info,Plan,Error))
  {
    ResumeDeactivate();
    LogLine("staging_error %s",Error.c_str());
    Sum.result="failed";
    Sum.error_name="STAGING_ERROR";
    Sum.reason=Error;
    Sum.code=1;
    return 1;
  }
  Ps5StatusResumeInfo(Plan.skipped_files,Plan.skipped_bytes);
  Ps5StatusTotals(Info.unpacked_bytes,SizeKnown,Plan.skipped_bytes);

  if (Cfg.space_check)
  {
    uint64 Available=0;
    int Err=0;
    if (!InfoOk || Info.size_unknown)
      LogLine("space_check path=%s result=skipped reason=unpacked_size_unknown",StagePath.c_str());
    else if (!QueryFreeSpace(StagePath,Available,Err))
      LogLine("space_check path=%s result=skipped reason=statvfs_failed errno=%d",StagePath.c_str(),Err);
    else
    {
      uint64 Remaining=Info.unpacked_bytes>Plan.skipped_bytes ? Info.unpacked_bytes-Plan.skipped_bytes:0;
      uint64 Needed=RequiredSpace(Remaining);
      bool Enough=Available>=Needed;
      LogLine("space_check path=%s result=%s unpacked_bytes=%llu needed_bytes=%llu available_bytes=%llu needed=\"%s\" available=\"%s\"",
              StagePath.c_str(),Enough ? "ok":"insufficient",
              (unsigned long long)Info.unpacked_bytes,(unsigned long long)Needed,
              (unsigned long long)Available,HumanBytes(Needed).c_str(),HumanBytes(Available).c_str());
      if (!Enough)
      {
        LogLine("space_error archive=%s path=%s needed_bytes=%llu available_bytes=%llu error=NO_SPACE",
                ArchivePath.c_str(),Cfg.extract_location.c_str(),
                (unsigned long long)Needed,(unsigned long long)Available);
        CleanupAfterFailure(Cfg,StagePath,"no_space",PS5E_NO_SPACE);
        Sum.result="failed";
        Sum.error_name=Ps5ErrorName(PS5E_NO_SPACE);
        Sum.reason="not enough space on "+Cfg.extract_location+": need "+HumanBytes(Needed)+
                   ", free "+HumanBytes(Available);
        Sum.code=Ps5ErrorExitCode(PS5E_NO_SPACE);
        return Sum.code;
      }
    }
  }

  uint64 ExtractStart=NowMs();
  Ps5ArchiveResult R;
  Ps5StatusPhase("extracting");
  if (Plan.resumed && Info.files>0 && Plan.skipped_files>=Info.files)
  {
    LogLine("resume archive=%s action=all_files_done skipped_files=%llu skipped_bytes=%llu",
            ArchivePath.c_str(),(unsigned long long)Plan.skipped_files,(unsigned long long)Plan.skipped_bytes);
    R.SetSuccess();
  }
  else
  {
    R=RunArchiveEngine(Type,Cfg,ArchivePath,StagePath);
    if (R.error==PS5E_NO_FILES && Plan.skipped_files>0)
    {
      // Everything left was already extracted by the interrupted run.
      LogLine("resume archive=%s action=nothing_left skipped_files=%llu",ArchivePath.c_str(),
              (unsigned long long)Plan.skipped_files);
      R.SetSuccess();
    }
  }
  uint64 ExtractMs=NowMs()-ExtractStart;
  LogEngineResult("extract_result",ArchivePath,Type,R,ExtractMs);
  int Code=R.code;
  if (R.error!=PS5E_NONE)
  {
    CleanupAfterFailure(Cfg,StagePath,"extract_failed",R.error);
    Sum.result="failed";
    Sum.error_name=Ps5ErrorName(R.error);
    Sum.reason=R.reason;
    if (!R.missing_volume.empty())
      Sum.reason+=": "+BaseName(R.missing_volume);
    Sum.failed_file=R.failed_file;
    Sum.code=Code;
    return Code;
  }
  FinishResumeSuccess(Cfg);
  Ps5UnrarProgress(100);
  Ps5StatusPhase("installing");

  uint64 StageBytes=TreeSize(StagePath);
  if (Plan.resumed)
    LogLine("resume archive=%s action=completed skipped_files=%llu skipped_bytes=%llu extracted_bytes=%llu",
            ArchivePath.c_str(),(unsigned long long)Plan.skipped_files,(unsigned long long)Plan.skipped_bytes,
            (unsigned long long)(StageBytes>Plan.skipped_bytes ? StageBytes-Plan.skipped_bytes:0));
  Sum.unpacked_known=true;
  Sum.unpacked=StageBytes;

  std::string TitleId;
  std::string FinalPath;
  uint64 NormalizeStart=NowMs();
  NormalizeResult Result=NormalizeExtractedApp(Cfg,StagePath,TitleId,FinalPath,Error);
  if (Result==NORMALIZE_ERROR)
  {
    LogLine("normalize_error %s",Error.c_str());
    CleanupAfterFailure(Cfg,StagePath,"normalize_failed",PS5E_BAD_ARCHIVE);
    Sum.result="failed";
    Sum.error_name="LAYOUT_ERROR";
    Sum.reason=Error;
    Sum.code=1;
    return 1;
  }
  uint64 NormalizeMs=NowMs()-NormalizeStart;

  RemoveTree(StagePath,Error);

  if (Result==NORMALIZE_SKIPPED)
  {
    LogLine("skip archive=%s archive_type=%s title_id=%s final_path=%s extract_ms=%llu normalize_ms=%llu reason=already_installed",
            ArchivePath.c_str(),ArchiveTypeName(Type),TitleId.c_str(),FinalPath.c_str(),
            (unsigned long long)ExtractMs,(unsigned long long)NormalizeMs);
    Sum.result="skipped";
    Sum.reason=TitleId+" already installed";
    Sum.final_path=FinalPath;
    Sum.code=Code;
    return Code;
  }

  if (Cfg.delete_after)
    DeleteArchiveFiles(ArchivePath,Type);

  LogLine("done archive=%s archive_type=%s title_id=%s final_path=%s extract_ms=%llu normalize_ms=%llu",
          ArchivePath.c_str(),ArchiveTypeName(Type),TitleId.c_str(),FinalPath.c_str(),
          (unsigned long long)ExtractMs,(unsigned long long)NormalizeMs);
  Installed=true;
  Sum.result="installed";
  Sum.final_path=FinalPath;
  Sum.code=Code;
  return Code;
}

static int ExtractArchive(const PayloadConfig &Cfg,const std::string &ArchivePath,
                          const std::string &SidecarConfigPath,size_t Index,size_t Total,
                          bool AutoMode,bool &Installed)
{
  ArchiveSummary Sum;
  Sum.archive_path=ArchivePath;
  Sum.type=ARCHIVE_UNKNOWN;
  Sum.test=Cfg.test_only;
  Sum.result="failed";
  Sum.error_name="none";
  Sum.code=RARX_FATAL;
  Sum.start_ms=NowMs();
  Sum.unpacked_known=false;
  Sum.unpacked=0;
  int Code=ExtractArchiveInner(Cfg,ArchivePath,SidecarConfigPath,Index,Total,AutoMode,Installed,Sum);
  if (Sum.result!="failed")
    Sum.error_name="none";
  EmitSummary(Sum);
  Ps5StatusEndArchive(Sum.result,Sum.error_name,Sum.reason,NowMs()-Sum.start_ms,Sum.unpacked_known,
                      Sum.unpacked,Sum.final_path);
  return Code;
}

static void PrioritizeResumable(const PayloadConfig &Cfg,std::vector<std::string> &Archives)
{
  if (!Cfg.resume || Cfg.test_only || Archives.size()<2)
    return;
  ResumeStateFile S;
  if (!LoadResumeState(ResumeStatePath(Cfg),S))
    return;
  for (size_t I=1;I<Archives.size();I++)
    if (Archives[I]==S.archive)
    {
      std::string A=Archives[I];
      Archives.erase(Archives.begin()+I);
      Archives.insert(Archives.begin(),A);
      LogLine("resume queue_priority archive=%s previous_position=%u",A.c_str(),(unsigned)(I+1));
      return;
    }
}

static void StartWebServer(const PayloadConfig &Cfg,size_t QueueSize)
{
  if (QueueSize==0)
    return;
  if (Cfg.web_port<=0)
  {
    LogLine("web result=disabled web_port=0");
    return;
  }
  std::string Url,Error;
  if (!Ps5WebStart(Cfg.web_port,Url,Error))
  {
    LogLine("web result=fail port=%d error=\"%s\"",Cfg.web_port,Error.c_str());
    return;
  }
  bool KnownIp=Url.find("<console-ip>")==std::string::npos;
  LogLine("web result=listening bind=0.0.0.0 port=%d url=%s ip_known=%u",Cfg.web_port,Url.c_str(),KnownIp ? 1:0);
  if (KnownIp)
    Notify("UnRAR status page: %s",Url.c_str());
  else
    Notify("UnRAR status page on port %d",Cfg.web_port);
}

static void StopWebServer(const PayloadConfig &Cfg,int Code)
{
  Ps5StatusFinished(Code,Cfg.web_linger);
  if (!Ps5WebRunning())
    return;
  LogLine("web linger_s=%d",Cfg.web_linger);
  for (int I=0;I<Cfg.web_linger*10;I++)
    usleep(100*1000);
  Ps5WebStop();
  LogLine("web result=stopped");
}

static int RunQueue(const PayloadConfig &Cfg,const std::vector<std::string> &Archives,bool AutoMode)
{
  std::string Error;
  int FinalCode=RARX_SUCCESS;
  bool AnyInstalled=false;
  unsigned Tested=0,Failed=0,InstalledCount=0;
  for (size_t I=0;I<Archives.size();I++)
  {
    PayloadConfig ArchiveCfg=Cfg;
    std::string SidecarConfigPath;
    Ps5StatusQueue((unsigned)(I+1),(unsigned)Archives.size());
    if (!ApplySidecarConfigForArchive(ArchiveCfg,Archives[I],SidecarConfigPath,Error))
    {
      Notify("UnRAR error: %s",Error.c_str());
      LogLine("sidecar_config_error archive=%s error=%s",Archives[I].c_str(),Error.c_str());
      return 1;
    }

    ApplySchedulingConfig(ArchiveCfg);
    ProgressInterval=ArchiveCfg.progress;
    bool Installed=false;
    int Code=ExtractArchive(ArchiveCfg,Archives[I],SidecarConfigPath,I,Archives.size(),
                            AutoMode,Installed);
    if (ArchiveCfg.test_only)
    {
      // In test mode every queued archive is verified; keep the worst code.
      Tested++;
      if (Code!=RARX_SUCCESS && Code!=RARX_WARNING)
      {
        Failed++;
        FinalCode=Code;
      }
      else if (Code==RARX_WARNING && FinalCode==RARX_SUCCESS)
        FinalCode=Code;
      continue;
    }
    if (Code!=RARX_SUCCESS && Code!=RARX_WARNING)
    {
      LogLine("queue_done archives=%u installed=%u tested=%u failed=1 result=stopped_on_error code=%d",
              (unsigned)Archives.size(),InstalledCount,Tested,Code);
      return Code;
    }
    if (Code==RARX_WARNING)
      FinalCode=Code;
    if (Installed)
    {
      AnyInstalled=true;
      InstalledCount++;
      if (AutoMode)
        break;
    }
  }

  if (AutoMode && !AnyInstalled && Tested==0)
  {
    Notify("UnRAR: no new archives to extract");
    LogLine("queue_result reason=no_new_archives");
  }
  if (Tested>0 && Archives.size()>1)
    Notify("UnRAR test: %u archive(s) tested, %u failed",Tested,Failed);
  LogLine("queue_done archives=%u installed=%u tested=%u failed=%u code=%d",
          (unsigned)Archives.size(),InstalledCount,Tested,Failed,FinalCode);

  return FinalCode;
}

int main(int argc,char *argv[])
{
#ifdef _UNIX
  setlocale(LC_ALL,"");
#endif

  if (!MkdirAll(UNRAR_DATA_DIR))
  {
    Notify("UnRAR error: failed to create " UNRAR_DATA_DIR);
    return 1;
  }

  LockGuard Lock;
  if (!Lock.Acquire())
  {
    Notify("UnRAR: extraction already running");
    LogLine("lock_error extraction already running");
    return 1;
  }

  PayloadConfig Cfg;
  std::string Error;
  if (!LoadConfig(Cfg,Error))
  {
    Notify("UnRAR error: %s",Error.c_str());
    LogLine("config_error %s",Error.c_str());
    return 1;
  }
  LogLine("config_selected path=%s",Cfg.config_path.c_str());

  bool AutoMode=Cfg.filenames.empty();
  std::vector<std::string> Archives;
  if (!BuildArchiveQueue(Cfg,Archives,Error))
  {
    Notify("UnRAR error: %s",Error.c_str());
    LogLine("archive_error %s",Error.c_str());
    return 1;
  }

  if (argc>1 && argv[1]!=NULL && argv[1][0]!=0)
  {
    AutoMode=false;
    Archives.clear();
    std::vector<std::string> Keys;
    AddUniqueArchive(Archives,Keys,argv[1]);
  }

  ProgressInterval=Cfg.progress;
  PrioritizeResumable(Cfg,Archives);
  StartWebServer(Cfg,Archives.size());

  LogLine("queue config=%s archives=%u progress=%d test_only=%u resume=%u web_port=%d",Cfg.config_path.c_str(),
          (unsigned)Archives.size(),Cfg.progress,Cfg.test_only ? 1:0,Cfg.resume ? 1:0,Cfg.web_port);
  int Code=RunQueue(Cfg,Archives,AutoMode);
  // Release the lock before lingering so a new run is not blocked by the
  // status page (the new run just won't get the web port while it lingers).
  Lock.Release();
  StopWebServer(Cfg,Code);
  return Code;
}

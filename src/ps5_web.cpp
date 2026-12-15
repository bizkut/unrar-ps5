// Tiny read-only HTTP status server for unrar-ps5.
// Serves: /            HTML page (polls /status.json and /log with fetch)
//         /status.json current state as JSON
//         /log         last log lines as text/plain
// Runs in its own thread; each client is served by a short-lived detached
// thread (max 8 at once) with socket timeouts, so slow clients cannot stall
// the server and nothing here ever blocks the extraction thread.

#include "ps5_web.hpp"
#include "ps5_common.hpp"

#include <arpa/inet.h>
#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <deque>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <string>
#include <sys/socket.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>
#include <vector>

namespace {

const size_t LOG_RING_MAX=200;
const int MAX_CLIENTS=8;

pthread_mutex_t StatusMutex=PTHREAD_MUTEX_INITIALIZER;

struct StatusData
{
  std::string state;        // starting | running | finished
  std::string archive;
  std::string archive_type;
  std::string mode;         // extract | test
  std::string phase;
  std::string current_file;
  unsigned queue_index;
  unsigned queue_total;
  bool total_known;
  uint64_t total_bytes;
  uint64_t base_bytes;      // already done before this run (resume)
  uint64_t resume_files;
  uint64_t resume_bytes;
  uint64_t archive_start_ms;
  uint64_t queue_start_ms;
  int final_code;
  int linger_s;
  uint64_t finished_ms;
  std::string url;
  std::deque<std::string> log;
  std::vector<std::string> results; // pre-rendered JSON objects
  unsigned archive_seq;
};

// Allocated once and intentionally never freed: a client thread that is
// still finishing while the process exits must never see destroyed strings.
StatusData &Status=*new StatusData();
std::atomic<uint64_t> EngineBytes(0);
std::atomic<int> EnginePercent(0);
std::atomic<uint64_t> SpeedBps(0);

std::atomic<bool> StopFlag(false);
std::atomic<int> ActiveClients(0);
// Sockets of the client threads, so Ps5WebStop can shut them down.
pthread_mutex_t ClientMutex=PTHREAD_MUTEX_INITIALIZER;
int ClientFds[MAX_CLIENTS]={-1,-1,-1,-1,-1,-1,-1,-1};
const int REQUEST_DEADLINE_MS=5000;   // whole request must arrive within 5 s
const int RESPONSE_DEADLINE_MS=10000; // whole response must be sent within 10 s
std::atomic<bool> Running(false);
int ListenFd=-1;
pthread_t ServerThread;

uint64_t NowMsW()
{
  struct timespec Ts;
  clock_gettime(CLOCK_MONOTONIC,&Ts);
  return (uint64_t)Ts.tv_sec*1000+(uint64_t)Ts.tv_nsec/1000000;
}

struct Lock
{
  Lock() { pthread_mutex_lock(&StatusMutex); }
  ~Lock() { pthread_mutex_unlock(&StatusMutex); }
};

// Length of a valid UTF-8 sequence starting at In[I], 0 if invalid.
size_t Utf8SeqLen(const std::string &In,size_t I)
{
  unsigned char C=(unsigned char)In[I];
  size_t Len=0;
  unsigned Min=0;
  if (C>=0xc2 && C<=0xdf) { Len=2; Min=0x80; }
  else if (C>=0xe0 && C<=0xef) { Len=3; Min=0x800; }
  else if (C>=0xf0 && C<=0xf4) { Len=4; Min=0x10000; }
  else return 0;
  if (I+Len>In.size())
    return 0;
  unsigned Cp=C&(0xff>>(Len+1));
  for (size_t K=1;K<Len;K++)
  {
    unsigned char D=(unsigned char)In[I+K];
    if ((D&0xc0)!=0x80)
      return 0;
    Cp=(Cp<<6)|(D&0x3f);
  }
  if (Cp<Min || Cp>0x10ffff || (Cp>=0xd800 && Cp<=0xdfff))
    return 0;
  return Len;
}

// JSON string escaping. File names come from archives and may contain
// quotes, backslashes, control characters or invalid UTF-8 (e.g. CP437 ZIP
// names); invalid bytes become U+FFFD so the output is always valid JSON.
std::string JsonEscape(const std::string &In)
{
  std::string Out;
  Out.reserve(In.size()+8);
  for (size_t I=0;I<In.size();I++)
  {
    unsigned char C=(unsigned char)In[I];
    if (C>=0x80)
    {
      size_t Len=Utf8SeqLen(In,I);
      if (Len==0)
        Out+="\\ufffd";
      else
      {
        Out.append(In,I,Len);
        I+=Len-1;
      }
      continue;
    }
    switch(C)
    {
      case '"': Out+="\\\""; break;
      case '\\': Out+="\\\\"; break;
      case '\n': Out+="\\n"; break;
      case '\r': Out+="\\r"; break;
      case '\t': Out+="\\t"; break;
      default:
        if (C<0x20 || C==0x7f)
        {
          char Buf[8];
          snprintf(Buf,sizeof(Buf),"\\u%04x",C);
          Out+=Buf;
        }
        else
          Out+=(char)C;
    }
  }
  return Out;
}

std::string Q(const std::string &S) { return "\""+JsonEscape(S)+"\""; }

std::string U64(uint64_t V)
{
  char Buf[32];
  snprintf(Buf,sizeof(Buf),"%llu",(unsigned long long)V);
  return Buf;
}

std::string BuildStatusJson()
{
  Lock L;
  uint64_t Now=NowMsW();
  uint64_t Done=Status.base_bytes+EngineBytes.load();
  if (Status.total_known && Done>Status.total_bytes)
    Done=Status.total_bytes;
  int Percent=EnginePercent.load();
  if (Status.total_known && Status.total_bytes>0)
    Percent=(int)(Done*100/Status.total_bytes);
  if (Status.phase=="done")
    Percent=100;
  uint64_t Speed=SpeedBps.load();
  long long Eta=-1;
  if (Status.state=="running" && Status.total_known && Speed>0 && Status.total_bytes>=Done)
    Eta=(long long)((Status.total_bytes-Done)/Speed);

  std::string J="{";
  J+="\"state\":"+Q(Status.state);
  J+=",\"archive\":"+Q(Status.archive);
  J+=",\"archive_type\":"+Q(Status.archive_type);
  J+=",\"mode\":"+Q(Status.mode);
  J+=",\"phase\":"+Q(Status.phase);
  J+=",\"queue_index\":"+U64(Status.queue_index);
  J+=",\"queue_total\":"+U64(Status.queue_total);
  J+=",\"percent\":"+U64((uint64_t)(Percent<0 ? 0:Percent));
  J+=",\"bytes_done\":"+U64(Done);
  J+=",\"bytes_total\":"+(Status.total_known ? U64(Status.total_bytes):std::string("null"));
  J+=",\"speed_bps\":"+U64(Speed);
  J+=",\"eta_s\":"+(Eta>=0 ? U64((uint64_t)Eta):std::string("null"));
  J+=",\"current_file\":"+Q(Status.current_file);
  J+=",\"archive_elapsed_s\":"+U64(Status.archive_start_ms ? (Now-Status.archive_start_ms)/1000:0);
  J+=",\"queue_elapsed_s\":"+U64(Status.queue_start_ms ? (Now-Status.queue_start_ms)/1000:0);
  J+=",\"resume\":{\"skipped_files\":"+U64(Status.resume_files)+",\"skipped_bytes\":"+U64(Status.resume_bytes)+"}";
  J+=",\"final_code\":"+(Status.state=="finished" ? U64((uint64_t)Status.final_code):std::string("null"));
  long long Linger=-1;
  if (Status.state=="finished")
  {
    long long Left=(long long)Status.linger_s-(long long)((Now-Status.finished_ms)/1000);
    Linger=Left<0 ? 0:Left;
  }
  J+=",\"linger_remaining_s\":"+(Linger>=0 ? U64((uint64_t)Linger):std::string("null"));
  J+=",\"url\":"+Q(Status.url);
  J+=",\"results\":[";
  for (size_t I=0;I<Status.results.size();I++)
    J+=(I ? ",":"")+Status.results[I];
  J+="]}";
  return J;
}

std::string BuildLogText(size_t MaxLines)
{
  Lock L;
  std::string T;
  size_t Start=Status.log.size()>MaxLines ? Status.log.size()-MaxLines:0;
  for (size_t I=Start;I<Status.log.size();I++)
  {
    T+=Status.log[I];
    T+="\n";
  }
  return T;
}

const char IndexHtml[]=
"<!DOCTYPE html><html><head><meta charset=\"utf-8\">"
"<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
"<title>unrar-ps5</title>"
"<noscript><meta http-equiv=\"refresh\" content=\"3\"></noscript>"
"<style>body{font-family:sans-serif;background:#111;color:#ddd;margin:16px}"
"h1{font-size:20px}table{border-collapse:collapse}td{padding:3px 10px 3px 0;vertical-align:top}"
"td:first-child{color:#999}.bar{background:#333;height:18px;width:100%;max-width:640px;border-radius:4px}"
".fill{background:#3a7;height:18px;border-radius:4px;width:0}"
"pre{background:#000;padding:8px;font-size:12px;max-height:420px;overflow:auto;white-space:pre-wrap}"
".err{color:#f66}.ok{color:#6c6}</style></head><body>"
"<h1>unrar-ps5 status</h1>"
"<div class=\"bar\"><div class=\"fill\" id=\"fill\"></div></div>"
"<table id=\"t\"></table><h3>Results</h3><table id=\"r\"></table>"
"<h3>Log (last 50 lines)</h3><pre id=\"log\"></pre>"
"<script>"
"function hb(b){if(b==null)return'?';var u=['B','KiB','MiB','GiB','TiB'],i=0;while(b>=1024&&i<4){b/=1024;i++}return(i?b.toFixed(2):b)+' '+u[i]}"
"function ht(s){if(s==null)return'?';var h=Math.floor(s/3600),m=Math.floor(s/60)%60,x=s%60;return(h?h+'h':'')+(h||m?m+'m':'')+x+'s'}"
"function esc(s){return String(s).replace(/[&<>]/g,function(c){return{'&':'&amp;','<':'&lt;','>':'&gt;'}[c]})}"
"function row(k,v){return'<tr><td>'+k+'</td><td>'+v+'</td></tr>'}"
"function st(){fetch('/status.json',{cache:'no-store'}).then(function(r){return r.json()}).then(function(s){"
"document.getElementById('fill').style.width=s.percent+'%';"
"var h=row('State',esc(s.state)+(s.phase?' / '+esc(s.phase):''))+row('Archive',esc(s.archive)+' ('+esc(s.archive_type)+')')"
"+row('Mode',esc(s.mode))+row('Queue',s.queue_index+' / '+s.queue_total)+row('Progress',s.percent+' %')"
"+row('Bytes',hb(s.bytes_done)+' / '+hb(s.bytes_total))+row('Speed',hb(s.speed_bps)+'/s')+row('ETA',ht(s.eta_s))"
"+row('Current file',esc(s.current_file))+row('Elapsed',ht(s.archive_elapsed_s))"
"+(s.resume.skipped_files?row('Resumed','skipped '+s.resume.skipped_files+' files, '+hb(s.resume.skipped_bytes)):'')"
"+(s.state=='finished'?row('Finished','exit code '+s.final_code+', server stops in '+s.linger_remaining_s+' s'):'');"
"document.getElementById('t').innerHTML=h;var r='';s.results.forEach(function(x){"
"r+='<tr><td>'+esc(x.archive)+'</td><td class=\"'+(x.result=='failed'?'err':'ok')+'\">'+esc(x.result)+(x.error!='none'?' ['+esc(x.error)+'] '+esc(x.reason):'')+'</td><td>'+ht(Math.round(x.elapsed_ms/1000))+'</td><td>'+hb(x.unpacked_bytes)+'</td><td>'+esc(x.final_path)+'</td></tr>'});"
"document.getElementById('r').innerHTML=r}).catch(function(){})}"
"function lg(){fetch('/log',{cache:'no-store'}).then(function(r){return r.text()}).then(function(t){var e=document.getElementById('log');e.textContent=t;e.scrollTop=e.scrollHeight}).catch(function(){})}"
"st();lg();setInterval(st,1000);setInterval(lg,2000);"
"</script></body></html>";

bool SendAll(int Fd,const char *Data,size_t Len,uint64_t Deadline)
{
  int Flags=0;
#ifdef MSG_NOSIGNAL
  Flags|=MSG_NOSIGNAL;
#endif
  while (Len>0)
  {
    if (NowMsW()>Deadline || StopFlag.load())
      return false; // slow reader: give up (each send() also has a 3 s timeout)
    ssize_t N=send(Fd,Data,Len,Flags);
    if (N<0)
    {
      if (errno==EINTR)
        continue;
      return false;
    }
    if (N==0)
      return false;
    Data+=N;
    Len-=(size_t)N;
  }
  return true;
}

void SendResponse(int Fd,int Code,const char *CodeText,const char *Type,const std::string &Body,bool Head)
{
  uint64_t Deadline=NowMsW()+RESPONSE_DEADLINE_MS;
  char Hdr[512];
  int N=snprintf(Hdr,sizeof(Hdr),
    "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %lu\r\n"
    "Cache-Control: no-store\r\nAccess-Control-Allow-Origin: *\r\nConnection: close\r\n\r\n",
    Code,CodeText,Type,(unsigned long)Body.size());
  if (N>0 && N<(int)sizeof(Hdr) && SendAll(Fd,Hdr,(size_t)N,Deadline) && !Head)
    SendAll(Fd,Body.data(),Body.size(),Deadline);
}

void SetSockTimeouts(int Fd,int Seconds)
{
  struct timeval Tv;
  Tv.tv_sec=Seconds;
  Tv.tv_usec=0;
  setsockopt(Fd,SOL_SOCKET,SO_RCVTIMEO,&Tv,sizeof(Tv));
  setsockopt(Fd,SOL_SOCKET,SO_SNDTIMEO,&Tv,sizeof(Tv));
#ifdef SO_NOSIGPIPE
  int One=1;
  setsockopt(Fd,SOL_SOCKET,SO_NOSIGPIPE,&One,sizeof(One));
#endif
}

void HandleClient(int Fd)
{
  SetSockTimeouts(Fd,3);
  char Buf[2048];
  size_t Got=0;
  uint64_t Deadline=NowMsW()+REQUEST_DEADLINE_MS;
  // Read until end of request line/headers (or buffer full / timeout). The
  // overall deadline stops "slowloris" clients that trickle bytes forever.
  while (Got<sizeof(Buf)-1)
  {
    uint64_t Now=NowMsW();
    if (Now>=Deadline || StopFlag.load())
      break;
    struct pollfd P;
    P.fd=Fd;
    P.events=POLLIN;
    P.revents=0;
    int Wait=(int)std::min<uint64_t>(Deadline-Now,250);
    int R=poll(&P,1,Wait);
    if (R<0 && errno==EINTR)
      continue;
    if (R<=0)
      continue;
    ssize_t N=recv(Fd,Buf+Got,sizeof(Buf)-1-Got,0);
    if (N<=0)
      break;
    Got+=(size_t)N;
    Buf[Got]=0;
    if (strstr(Buf,"\r\n\r\n")!=NULL || strstr(Buf,"\n\n")!=NULL)
      break;
  }
  Buf[Got]=0;
  if (Got==0)
    return;
  if (strchr(Buf,'\n')==NULL)
  {
    // No complete request line within the deadline / 2 KiB.
    SendResponse(Fd,Got>=sizeof(Buf)-1 ? 414:408,Got>=sizeof(Buf)-1 ? "URI Too Long":"Request Timeout",
                 "text/plain","bad request\n",false);
    return;
  }

  char Method[8]={0};
  char Path[256]={0};
  if (sscanf(Buf,"%7s %255s",Method,Path)!=2)
  {
    SendResponse(Fd,400,"Bad Request","text/plain","bad request\n",false);
    return;
  }
  bool Head=strcmp(Method,"HEAD")==0;
  if (strcmp(Method,"GET")!=0 && !Head)
  {
    SendResponse(Fd,405,"Method Not Allowed","text/plain","read-only server: only GET is supported\n",false);
    return;
  }
  char *QueryPos=strchr(Path,'?');
  if (QueryPos!=NULL)
    *QueryPos=0;

  if (strcmp(Path,"/")==0 || strcmp(Path,"/index.html")==0)
    SendResponse(Fd,200,"OK","text/html; charset=utf-8",IndexHtml,Head);
  else if (strcmp(Path,"/status.json")==0)
    SendResponse(Fd,200,"OK","application/json",BuildStatusJson(),Head);
  else if (strcmp(Path,"/log")==0)
    SendResponse(Fd,200,"OK","text/plain; charset=utf-8",BuildLogText(LOG_RING_MAX),Head);
  else if (strcmp(Path,"/log50")==0)
    SendResponse(Fd,200,"OK","text/plain; charset=utf-8",BuildLogText(50),Head);
  else
    SendResponse(Fd,404,"Not Found","text/plain","not found\n",Head);
}

void *ClientThread(void *Arg)
{
  int Slot=(int)(intptr_t)Arg;
  pthread_mutex_lock(&ClientMutex);
  int Fd=ClientFds[Slot];
  pthread_mutex_unlock(&ClientMutex);
  HandleClient(Fd);
  // Release the slot before closing so Ps5WebStop never shuts down a reused
  // descriptor number.
  pthread_mutex_lock(&ClientMutex);
  ClientFds[Slot]=-1;
  pthread_mutex_unlock(&ClientMutex);
  shutdown(Fd,SHUT_RDWR);
  close(Fd);
  ActiveClients--;
  return NULL;
}

int TakeClientSlot(int Fd)
{
  pthread_mutex_lock(&ClientMutex);
  int Slot=-1;
  for (int I=0;I<MAX_CLIENTS;I++)
    if (ClientFds[I]<0)
    {
      ClientFds[I]=Fd;
      Slot=I;
      break;
    }
  pthread_mutex_unlock(&ClientMutex);
  return Slot;
}

void SetBlocking(int Fd,bool Blocking)
{
  int Fl=fcntl(Fd,F_GETFL,0);
  if (Fl<0)
    return;
  fcntl(Fd,F_SETFL,Blocking ? (Fl & ~O_NONBLOCK):(Fl | O_NONBLOCK));
}

void SampleSpeed()
{
  static uint64_t Times[8];
  static uint64_t Bytes[8];
  static unsigned Count=0;
  static unsigned Seq=(unsigned)-1;
  unsigned CurSeq;
  {
    Lock L;
    CurSeq=Status.archive_seq;
  }
  if (CurSeq!=Seq)
  {
    Seq=CurSeq;
    Count=0;
    SpeedBps=0;
  }
  uint64_t Now=NowMsW();
  uint64_t B=EngineBytes.load();
  if (Count==8)
  {
    memmove(Times,Times+1,sizeof(Times[0])*7);
    memmove(Bytes,Bytes+1,sizeof(Bytes[0])*7);
    Count=7;
  }
  Times[Count]=Now;
  Bytes[Count]=B;
  Count++;
  if (Count>=2 && Times[Count-1]>Times[0] && Bytes[Count-1]>=Bytes[0])
    SpeedBps=(Bytes[Count-1]-Bytes[0])*1000/(Times[Count-1]-Times[0]);
}

void *ServerMain(void *)
{
  uint64_t LastSample=0;
  while (!StopFlag.load())
  {
    struct pollfd P;
    P.fd=ListenFd;
    P.events=POLLIN;
    P.revents=0;
    int R=poll(&P,1,250);
    uint64_t Now=NowMsW();
    if (Now-LastSample>=1000)
    {
      LastSample=Now;
      SampleSpeed();
    }
    if (R<=0 || (P.revents & POLLIN)==0)
      continue;
    // The listening socket is non-blocking: a client that disconnects
    // between poll() and accept() cannot block this thread (and Ps5WebStop).
    int Fd=accept(ListenFd,NULL,NULL);
    if (Fd<0)
      continue;
    // FreeBSD (PS5) accept() inherits O_NONBLOCK from the listener; the
    // client code relies on blocking sockets with SO_RCVTIMEO/SO_SNDTIMEO.
    SetBlocking(Fd,true);
    int Slot=TakeClientSlot(Fd);
    if (Slot<0)
    {
      static const char Busy[]="HTTP/1.1 503 Busy\r\nContent-Length: 5\r\nConnection: close\r\n\r\nbusy\n";
      int Flags=0;
#ifdef MSG_NOSIGNAL
      Flags|=MSG_NOSIGNAL;
#endif
#ifdef MSG_DONTWAIT
      Flags|=MSG_DONTWAIT;
#endif
      (void)!send(Fd,Busy,sizeof(Busy)-1,Flags);
      close(Fd);
      continue;
    }
    ActiveClients++;
    pthread_t T;
    pthread_attr_t Attr;
    pthread_attr_init(&Attr);
    pthread_attr_setdetachstate(&Attr,PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&Attr,256*1024);
    if (pthread_create(&T,&Attr,ClientThread,(void *)(intptr_t)Slot)!=0)
    {
      // No thread available: refuse instead of serving inline (a slow client
      // would otherwise stall the accept loop).
      pthread_mutex_lock(&ClientMutex);
      ClientFds[Slot]=-1;
      pthread_mutex_unlock(&ClientMutex);
      close(Fd);
      ActiveClients--;
    }
    pthread_attr_destroy(&Attr);
  }
  return NULL;
}

// Finds the local IPv4 used for the default route without sending packets
// (UDP connect only selects the route).
std::string DetectLocalIp()
{
  int S=socket(AF_INET,SOCK_DGRAM,0);
  if (S<0)
    return "";
  struct sockaddr_in Dst;
  memset(&Dst,0,sizeof(Dst));
  Dst.sin_family=AF_INET;
  Dst.sin_port=htons(53);
  Dst.sin_addr.s_addr=htonl(0x08080808);
  std::string Ip;
  if (connect(S,(struct sockaddr *)&Dst,sizeof(Dst))==0)
  {
    struct sockaddr_in Local;
    socklen_t Len=sizeof(Local);
    if (getsockname(S,(struct sockaddr *)&Local,&Len)==0 && Local.sin_addr.s_addr!=0)
    {
      char Buf[INET_ADDRSTRLEN];
      if (inet_ntop(AF_INET,&Local.sin_addr,Buf,sizeof(Buf))!=NULL)
        Ip=Buf;
    }
  }
  close(S);
  if (!Ip.empty())
    return Ip;
  // No default route (e.g. LAN without gateway): first up, non-loopback IPv4.
  struct ifaddrs *List=NULL;
  if (getifaddrs(&List)==0)
  {
    for (struct ifaddrs *A=List;A!=NULL;A=A->ifa_next)
    {
      if (A->ifa_addr==NULL || A->ifa_addr->sa_family!=AF_INET)
        continue;
      if ((A->ifa_flags & IFF_UP)==0 || (A->ifa_flags & IFF_LOOPBACK)!=0)
        continue;
      char Buf[INET_ADDRSTRLEN];
      if (inet_ntop(AF_INET,&((struct sockaddr_in *)A->ifa_addr)->sin_addr,Buf,sizeof(Buf))!=NULL)
      {
        Ip=Buf;
        break;
      }
    }
    freeifaddrs(List);
  }
  return Ip;
}

} // namespace

void Ps5StatusLog(const char *Line)
{
  Lock L;
  Status.log.push_back(Line);
  while (Status.log.size()>LOG_RING_MAX)
    Status.log.pop_front();
}

void Ps5StatusQueue(unsigned Index,unsigned Total)
{
  Lock L;
  if (Status.queue_start_ms==0)
    Status.queue_start_ms=NowMsW();
  Status.queue_index=Index;
  Status.queue_total=Total;
  Status.state="running";
}

void Ps5StatusBeginArchive(const std::string &Path,const char *Type,bool Test)
{
  Lock L;
  Status.archive=Path;
  Status.archive_type=Type ? Type:"";
  Status.mode=Test ? "test":"extract";
  Status.phase="starting";
  Status.current_file.clear();
  Status.total_known=false;
  Status.total_bytes=0;
  Status.base_bytes=0;
  Status.resume_files=0;
  Status.resume_bytes=0;
  Status.archive_start_ms=NowMsW();
  Status.archive_seq++;
  EngineBytes=0;
  EnginePercent=0;
  SpeedBps=0;
}

void Ps5StatusPhase(const char *Phase)
{
  Lock L;
  Status.phase=Phase;
}

void Ps5StatusTotals(uint64_t TotalBytes,bool Known,uint64_t BaseBytes)
{
  Lock L;
  Status.total_bytes=TotalBytes;
  Status.total_known=Known;
  Status.base_bytes=BaseBytes;
}

void Ps5StatusPercent(int Percent)
{
  EnginePercent=Percent;
}

void Ps5StatusResumeInfo(uint64_t Files,uint64_t Bytes)
{
  Lock L;
  Status.resume_files=Files;
  Status.resume_bytes=Bytes;
}

void Ps5StatusAddBytes(uint64_t Count)
{
  EngineBytes+=Count;
}

void Ps5StatusSetEngineBytes(uint64_t Bytes)
{
  EngineBytes=Bytes;
}

void Ps5StatusCurrentFile(const std::string &Name)
{
  Lock L;
  Status.current_file=Name;
}

void Ps5StatusEndArchive(const std::string &Result,const std::string &Error,const std::string &Reason,
                         uint64_t ElapsedMs,bool UnpackedKnown,uint64_t Unpacked,
                         const std::string &FinalPath)
{
  Lock L;
  Status.phase="done";
  std::string J="{\"archive\":"+Q(Status.archive)+",\"result\":"+Q(Result)+",\"error\":"+Q(Error)+
                ",\"reason\":"+Q(Reason)+",\"elapsed_ms\":"+U64(ElapsedMs)+
                ",\"unpacked_bytes\":"+(UnpackedKnown ? U64(Unpacked):std::string("null"))+
                ",\"final_path\":"+Q(FinalPath)+"}";
  Status.results.push_back(J);
  if (Status.results.size()>50)
    Status.results.erase(Status.results.begin());
}

void Ps5StatusFinished(int Code,int LingerSeconds)
{
  Lock L;
  Status.state="finished";
  Status.final_code=Code;
  Status.linger_s=LingerSeconds;
  Status.finished_ms=NowMsW();
  Status.current_file.clear();
}

bool Ps5WebStart(int Port,std::string &Url,std::string &Error)
{
  {
    Lock L;
    if (Status.state.empty())
      Status.state="starting";
  }
  signal(SIGPIPE,SIG_IGN);
  int Fd=socket(AF_INET,SOCK_STREAM,0);
  if (Fd<0)
  {
    Error=std::string("socket failed: ")+strerror(errno);
    return false;
  }
  int One=1;
  setsockopt(Fd,SOL_SOCKET,SO_REUSEADDR,&One,sizeof(One));
  struct sockaddr_in Addr;
  memset(&Addr,0,sizeof(Addr));
  Addr.sin_family=AF_INET;
  Addr.sin_port=htons((uint16_t)Port);
  Addr.sin_addr.s_addr=htonl(INADDR_ANY);
  if (bind(Fd,(struct sockaddr *)&Addr,sizeof(Addr))!=0)
  {
    Error=std::string("bind failed: ")+strerror(errno);
    close(Fd);
    return false;
  }
  if (listen(Fd,16)!=0)
  {
    Error=std::string("listen failed: ")+strerror(errno);
    close(Fd);
    return false;
  }
  SetBlocking(Fd,false);
  ListenFd=Fd;
  StopFlag=false;
  if (pthread_create(&ServerThread,NULL,ServerMain,NULL)!=0)
  {
    Error="pthread_create failed";
    close(Fd);
    ListenFd=-1;
    return false;
  }
  Running=true;
  std::string Ip=DetectLocalIp();
  char Buf[96];
  snprintf(Buf,sizeof(Buf),"http://%s:%d/",Ip.empty() ? "<console-ip>":Ip.c_str(),Port);
  Url=Buf;
  {
    Lock L;
    Status.url=Url;
  }
  return true;
}

void Ps5WebStop()
{
  if (!Running.load())
    return;
  StopFlag=true;
  pthread_join(ServerThread,NULL);
  close(ListenFd);
  ListenFd=-1;
  // Wake up client threads blocked in recv()/send() and wait for them, so no
  // client thread is still running when the payload exits.
  pthread_mutex_lock(&ClientMutex);
  for (int I=0;I<MAX_CLIENTS;I++)
    if (ClientFds[I]>=0)
      shutdown(ClientFds[I],SHUT_RDWR);
  pthread_mutex_unlock(&ClientMutex);
  for (int I=0;I<100 && ActiveClients.load()>0;I++)
    usleep(50*1000);
  Running=false;
}

bool Ps5WebRunning()
{
  return Running.load();
}

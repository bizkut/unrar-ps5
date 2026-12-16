#ifndef PS5_WEB_HPP
#define PS5_WEB_HPP

#include <stdint.h>
#include <string>

// Status store shared by the extraction code (writer) and the web server
// thread (reader). All setters are cheap and never block on network I/O.
void Ps5StatusLog(const char *Line);
void Ps5StatusQueue(unsigned Index,unsigned Total);
void Ps5StatusBeginArchive(const std::string &Path,const char *Type,bool Test);
void Ps5StatusPhase(const char *Phase);
void Ps5StatusTotals(uint64_t TotalBytes,bool Known,uint64_t BaseBytes);
void Ps5StatusPercent(int Percent);
void Ps5StatusResumeInfo(uint64_t Files,uint64_t Bytes);
void Ps5StatusEndArchive(const std::string &Result,const std::string &Error,const std::string &Reason,
                         uint64_t ElapsedMs,bool UnpackedKnown,uint64_t Unpacked,
                         const std::string &FinalPath);
void Ps5StatusFinished(int Code,int LingerSeconds);

// Starts the HTTP server thread on 0.0.0.0:Port. Url receives
// http://<ip>:<port>/ when the console IP can be determined.
bool Ps5WebStart(int Port,std::string &Url,std::string &Error);
void Ps5WebStop();
bool Ps5WebRunning();

#endif

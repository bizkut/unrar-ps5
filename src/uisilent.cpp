#ifdef PS5_PAYLOAD
// Diagnostic hooks implemented in ps5_payload.cpp. They let the payload see
// which file failed a CRC check, whether a password was requested and which
// volume is missing, instead of only the aggregated exit code.
void Ps5RarUiMessage(int Code,const wchar *Str0,const wchar *Str1);
void Ps5RarPasswordRequested(int Type,const std::wstring &FileName);
void Ps5RarFileStart(const std::wstring &FileName);
#endif

// Purely user interface function. Gets and returns user input.
UIASKREP_RESULT uiAskReplace(std::wstring &Name,int64 FileSize,RarTime *FileTime,uint Flags)
{
  return UIASKREP_R_REPLACE;
}




void uiStartArchiveExtract(bool Extract,const std::wstring &ArcName)
{
}


bool uiStartFileExtract(const std::wstring &FileName,bool Extract,bool Test,bool Skip)
{
#ifdef PS5_PAYLOAD
  Ps5RarFileStart(FileName);
#endif
  return true;
}


void uiExtractProgress(int64 CurFileSize,int64 TotalFileSize,int64 CurSize,int64 TotalSize)
{
}


void uiProcessProgress(const char *Command,int64 CurSize,int64 TotalSize)
{
}


void uiMsgStore::Msg()
{
#ifdef PS5_PAYLOAD
  Ps5RarUiMessage((int)Code,Str[0],Str[1]);
#endif
}


bool uiGetPassword(UIPASSWORD_TYPE Type,const std::wstring &FileName,
                   SecPassword *Password,CheckPassword *CheckPwd)
{
#ifdef PS5_PAYLOAD
  Ps5RarPasswordRequested((int)Type,FileName);
#endif
  return false;
}


bool uiIsGlobalPasswordSet()
{
  return false;
}


void uiAlarm(UIALARM_TYPE Type)
{
}


bool uiIsAborted()
{
  return false;
}


void uiGiveTick()
{
}


bool uiDictLimit(CommandData *Cmd,const std::wstring &FileName,uint64 DictSize,uint64 MaxDictSize)
{
#ifdef RARDLL
  if (Cmd->Callback!=nullptr &&
      Cmd->Callback(UCM_LARGEDICT,Cmd->UserData,(LPARAM)(DictSize/1024),(LPARAM)(MaxDictSize/1024))==1)
    return true; // Continue extracting if unrar.dll callback permits it.
#endif
  return false; // Stop extracting.
}


#ifndef SFX_MODULE
const wchar *uiGetMonthName(uint Month)
{
  return L"";
}


const wchar *uiGetWeekDayName(uint Day)
{
  return L"";
}
#endif


void uiEolAfterMsg()
{
}

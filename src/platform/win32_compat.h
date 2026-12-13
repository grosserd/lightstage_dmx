// Grosserd LightStage - Linux: the small part of the Win32 API the program uses, on POSIX.
// Only included when _WIN32 is not defined (the Windows build includes the real headers instead), so the Windows
// code stays exactly as it was. Paths: backslashes are turned into slashes on the way to the file system
// (Widen() does it for all wide file calls, the linker wraps fopen for everything else).
#pragma once
#ifndef _WIN32
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <cwchar>
#include <mutex>
#include <string>
#include <strings.h>
#include <thread>
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

//---------------------------------------------------------------- basic types
typedef uint32_t DWORD;
typedef int BOOL;
typedef unsigned int UINT;
typedef uint8_t BYTE;
typedef uint16_t WORD;
typedef int32_t LONG;
typedef uint8_t UCHAR;
typedef BYTE* PBYTE;
typedef BYTE* LPBYTE;
typedef void* HANDLE;
typedef void* HWND;
typedef wchar_t WCHAR;
typedef long HRESULT;
#ifndef TRUE
#define TRUE 1
#define FALSE 0
#endif
#ifndef MAX_PATH
#define MAX_PATH 4096
#endif
#define INVALID_HANDLE_VALUE ( (HANDLE)(intptr_t)-1 )
#define WINAPI
#define CALLBACK

struct POINT { LONG x = 0, y = 0; };
struct RECT { LONG left = 0, top = 0, right = 0, bottom = 0; };

//---------------------------------------------------------------- sockets (Winsock names on BSD sockets)
typedef int SOCKET;
#define INVALID_SOCKET ( -1 )
#define SOCKET_ERROR ( -1 )
struct WSADATA { int unused; };
#define MAKEWORD( a, b ) ( (WORD)( ( (BYTE)( a ) ) | ( (WORD)( (BYTE)( b ) ) ) << 8 ) )
inline int WSAStartup( WORD, WSADATA* ) { return 0; }
inline int WSACleanup() { return 0; }
inline int WSAGetLastError() { return errno; }
inline int closesocket( SOCKET s ) { return close( s ); }
inline int ioctlsocket( SOCKET s, long cmd, unsigned long* arg )
{
	if( cmd == (long)FIONBIO )
	{
		int fl = fcntl( s, F_GETFL, 0 );
		return fcntl( s, F_SETFL, *arg ? ( fl | O_NONBLOCK ) : ( fl & ~O_NONBLOCK ) );
	}
	int v      = 0;
	int r      = ioctl( s, cmd, &v );
	*arg       = (unsigned long)v;
	return r;
}
//Winsock takes a DWORD in ms for SO_RCVTIMEO / SO_SNDTIMEO, BSD a timeval: one helper for both
inline int LsSetSockTimeout( SOCKET s, int opt, DWORD ms )
{
	timeval tv;
	tv.tv_sec  = ms / 1000;
	tv.tv_usec = ( ms % 1000 ) * 1000;
	return setsockopt( s, SOL_SOCKET, opt, &tv, sizeof( tv ) );
}

//---------------------------------------------------------------- time, threads, events
inline void Sleep( DWORD ms ) { std::this_thread::sleep_for( std::chrono::milliseconds( ms ) ); }
inline UINT timeBeginPeriod( UINT ) { return 0; }
inline UINT timeEndPeriod( UINT ) { return 0; }
#define THREAD_PRIORITY_NORMAL 0
#define THREAD_PRIORITY_ABOVE_NORMAL 1
#define THREAD_PRIORITY_HIGHEST 2
#define THREAD_PRIORITY_TIME_CRITICAL 15
inline HANDLE GetCurrentThread() { return nullptr; }
BOOL SetThreadPriority( HANDLE, int prio );//best effort (nice / SCHED_FIFO need rights; failing is fine)

#define WAIT_OBJECT_0 0u
#define WAIT_TIMEOUT 258u
#define INFINITE 0xFFFFFFFFu
//auto-reset / manual-reset event like CreateEvent
HANDLE CreateEventW( void*, BOOL manualReset, BOOL initialState, const wchar_t* );
BOOL SetEvent( HANDLE h );
BOOL ResetEvent( HANDLE h );
DWORD WaitForSingleObject( HANDLE h, DWORD ms );
BOOL CloseHandle( HANDLE h );//events only (serial ports have their own code)

//---------------------------------------------------------------- process / system (performance mode, statistics)
typedef uint64_t ULONGLONG;
typedef unsigned long ULONG;
inline HANDLE GetCurrentProcess() { return nullptr; }
#define NORMAL_PRIORITY_CLASS 0x20
#define ABOVE_NORMAL_PRIORITY_CLASS 0x8000
BOOL SetPriorityClass( HANDLE, DWORD cls );//nice -5 / 0 (lowering needs rights, failing is fine)
struct PROCESS_POWER_THROTTLING_STATE { ULONG Version, ControlMask, StateMask; };
#define PROCESS_POWER_THROTTLING_CURRENT_VERSION 1
#define PROCESS_POWER_THROTTLING_EXECUTION_SPEED 0x1
enum PROCESS_INFORMATION_CLASS { ProcessPowerThrottling = 4 };
inline BOOL SetProcessInformation( HANDLE, PROCESS_INFORMATION_CLASS, void*, DWORD ) { return TRUE; }
inline HANDLE AvSetMmThreadCharacteristicsW( const wchar_t*, DWORD* ) { return nullptr; }
inline BOOL AvRevertMmThreadCharacteristics( HANDLE ) { return TRUE; }
struct FILETIME;
BOOL GetProcessTimes( HANDLE, FILETIME* create, FILETIME* exit, FILETIME* kernel, FILETIME* user );//100 ns units
struct SYSTEM_INFO { DWORD dwNumberOfProcessors; };
void GetSystemInfo( SYSTEM_INFO* si );
struct GUID { uint32_t Data1; uint16_t Data2, Data3; uint8_t Data4[ 8 ]; };
#define ERROR_SUCCESS 0
//"power plan" = CPU frequency governor (performance / powersave / schedutil ...)
DWORD PowerGetActiveScheme( void*, GUID** g );
DWORD PowerReadFriendlyName( void*, const GUID*, const GUID*, const GUID*, UCHAR* buf, DWORD* size );
inline void* LocalFree( void* p ) { free( p ); return nullptr; }

struct SYSTEMTIME { WORD wYear, wMonth, wDayOfWeek, wDay, wHour, wMinute, wSecond, wMilliseconds; };
struct FILETIME { DWORD dwLowDateTime, dwHighDateTime; };
void GetLocalTime( SYSTEMTIME* t );
BOOL FileTimeToLocalFileTime( const FILETIME* in, FILETIME* out );
BOOL FileTimeToSystemTime( const FILETIME* in, SYSTEMTIME* out );//FILETIME here = Unix time (already local after the call above)

//---------------------------------------------------------------- files (wide = UTF-32 on Linux, converted to UTF-8)
#define INVALID_FILE_ATTRIBUTES ( (DWORD)-1 )
#define FILE_ATTRIBUTE_DIRECTORY 0x10
#define FILE_ATTRIBUTE_NORMAL 0x80
#define MOVEFILE_REPLACE_EXISTING 0x1
#define MOVEFILE_COPY_ALLOWED 0x2
#define MOVEFILE_WRITE_THROUGH 0x8
enum GET_FILEEX_INFO_LEVELS { GetFileExInfoStandard };
struct WIN32_FILE_ATTRIBUTE_DATA
{
	DWORD dwFileAttributes;
	FILETIME ftCreationTime, ftLastAccessTime, ftLastWriteTime;
	DWORD nFileSizeHigh, nFileSizeLow;
};
std::string LsPathW( const wchar_t* p );//wide path -> UTF-8 path with '/'
std::string LsPath( const char* p );   //UTF-8 path with '/'
BOOL CreateDirectoryW( const wchar_t* p, void* );
BOOL CreateDirectoryA( const char* p, void* );
BOOL DeleteFileW( const wchar_t* p );
BOOL RemoveDirectoryA( const char* p );
BOOL RemoveDirectoryW( const wchar_t* p );
//USERPROFILE / APPDATA / TEMP are answered with the Linux folders (home, ~/.config, /tmp)
DWORD GetEnvironmentVariableW( const wchar_t* name, wchar_t* buf, DWORD n );
BOOL DeleteFileA( const char* p );
BOOL MoveFileExW( const wchar_t* from, const wchar_t* to, DWORD flags );
BOOL CopyFileW( const wchar_t* from, const wchar_t* to, BOOL failIfExists );
DWORD GetFileAttributesW( const wchar_t* p );
DWORD GetFileAttributesA( const char* p );
BOOL GetFileAttributesExW( const wchar_t* p, GET_FILEEX_INFO_LEVELS, WIN32_FILE_ATTRIBUTE_DATA* out );
DWORD GetTempPathW( DWORD n, wchar_t* buf );
FILE* _wfopen( const wchar_t* p, const wchar_t* mode );
inline int _wfopen_s( FILE** f, const wchar_t* p, const wchar_t* mode )
{
	*f = _wfopen( p, mode );
	return *f ? 0 : errno ? errno : 1;
}
#define _SH_DENYWR 0x20
inline FILE* _wfsopen( const wchar_t* p, const wchar_t* mode, int ) { return _wfopen( p, mode ); }

//---------------------------------------------------------------- text (UTF-8 <-> wchar_t = UTF-32)
#define CP_UTF8 65001
int WideCharToMultiByte( UINT cp, DWORD flags, const wchar_t* w, int n, char* out, int outSize, const char* defChar, BOOL* usedDef );
int MultiByteToWideChar( UINT cp, DWORD flags, const char* s, int n, wchar_t* out, int outSize );

//---------------------------------------------------------------- CRT names
#define sscanf_s sscanf
#define _stricmp strcasecmp
#define _strnicmp strncasecmp
#define _wtoi( s ) ( (int)wcstol( ( s ), nullptr, 10 ) )
#define _wtof( s ) wcstod( ( s ), nullptr )
inline int localtime_s( struct tm* out, const time_t* t ) { return localtime_r( t, out ) ? 0 : 1; }
inline void OutputDebugStringA( const char* ) {}

//---------------------------------------------------------------- UI: message boxes, file dialogs, cursor, shell
#define MB_OK 0x0
#define MB_YESNOCANCEL 0x3
#define MB_YESNO 0x4
#define MB_ICONERROR 0x10
#define MB_ICONQUESTION 0x20
#define MB_ICONWARNING 0x30
#define MB_ICONINFORMATION 0x40
#define IDOK 1
#define IDCANCEL 2
#define IDYES 6
#define IDNO 7
//zenity / kdialog when available, else the terminal (and "no" for questions)
int MessageBoxW( HWND, const wchar_t* text, const wchar_t* title, UINT type );
int MessageBoxA( HWND, const char* text, const char* title, UINT type );

#define OFN_READONLY 0x1
#define OFN_OVERWRITEPROMPT 0x2
#define OFN_HIDEREADONLY 0x4
#define OFN_NOCHANGEDIR 0x8
#define OFN_PATHMUSTEXIST 0x800
#define OFN_FILEMUSTEXIST 0x1000
#define OFN_EXPLORER 0x80000
struct OPENFILENAMEW
{
	DWORD lStructSize       = 0;
	HWND hwndOwner          = nullptr;
	void* hInstance         = nullptr;
	const wchar_t* lpstrFilter = nullptr;//"Name\0*.a;*.b\0Name\0*.*\0" (Win32 list)
	wchar_t* lpstrCustomFilter = nullptr;
	DWORD nMaxCustFilter    = 0;
	DWORD nFilterIndex      = 0;
	wchar_t* lpstrFile      = nullptr;//in: initial name / path, out: chosen path
	DWORD nMaxFile          = 0;
	wchar_t* lpstrFileTitle = nullptr;
	DWORD nMaxFileTitle     = 0;
	const wchar_t* lpstrInitialDir = nullptr;
	const wchar_t* lpstrTitle      = nullptr;
	DWORD Flags             = 0;
	WORD nFileOffset = 0, nFileExtension = 0;
	const wchar_t* lpstrDefExt = nullptr;
};
//zenity (GNOME, most desktops) or kdialog (KDE); FALSE = cancelled or no dialog program
BOOL GetOpenFileNameW( OPENFILENAMEW* of );
BOOL GetSaveFileNameW( OPENFILENAMEW* of );

inline HWND GetActiveWindow() { return nullptr; }
//mouse position in window coordinates (GLFW); ScreenToClient is then a no-op
BOOL GetCursorPos( POINT* p );
inline BOOL ScreenToClient( HWND, POINT* ) { return TRUE; }

#define SW_SHOWNORMAL 1
//opens a URL / file with the desktop's default program (xdg-open)
HANDLE ShellExecuteA( HWND, const char* op, const char* file, const char* params, const char* dir, int show );

namespace ls
{
void LsSetWindow( void* glfwWindow );//for GetCursorPos
std::string LsDocumentsDir();      //XDG documents folder (Resolume preset location)
std::string LsFindProgram( const char* name );//full path or "" (PATH search)
}//namespace ls
#endif

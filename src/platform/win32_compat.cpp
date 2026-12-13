// Grosserd LightStage - Linux implementation of the Win32 subset (see win32_compat.h)
#ifndef _WIN32
#include "win32_compat.h"
#include "../common.h"
#include <GLFW/glfw3.h>
#include <filesystem>
#include <pthread.h>
#include <sched.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <vector>

namespace fs = std::filesystem;

//---------------------------------------------------------------- paths
std::string LsPath( const char* p )
{
	std::string s = p ? p : "";
	for( char& c : s )
		if( c == '\\' ) c = '/';
	return s;
}
std::string LsPathW( const wchar_t* p ) { return LsPath( ls::Narrow( p ? p : L"" ).c_str() ); }

//the linker routes every fopen of the program (ImGui fonts, stb, ufbx, self test ...) through here
extern "C" FILE* __real_fopen( const char* path, const char* mode );
extern "C" FILE* __wrap_fopen( const char* path, const char* mode )
{
	if( path && strchr( path, '\\' ) ) return __real_fopen( LsPath( path ).c_str(), mode );
	return __real_fopen( path, mode );
}

BOOL CreateDirectoryW( const wchar_t* p, void* ) { return mkdir( LsPathW( p ).c_str(), 0755 ) == 0; }
BOOL CreateDirectoryA( const char* p, void* ) { return mkdir( LsPath( p ).c_str(), 0755 ) == 0; }
BOOL DeleteFileW( const wchar_t* p ) { return unlink( LsPathW( p ).c_str() ) == 0; }
BOOL DeleteFileA( const char* p ) { return unlink( LsPath( p ).c_str() ) == 0; }
BOOL RemoveDirectoryA( const char* p ) { return rmdir( LsPath( p ).c_str() ) == 0; }
BOOL RemoveDirectoryW( const wchar_t* p ) { return rmdir( LsPathW( p ).c_str() ) == 0; }
DWORD GetEnvironmentVariableW( const wchar_t* name, wchar_t* buf, DWORD n )
{
	std::string k = ls::Narrow( name ? name : L"" ), v;
	const char* home = getenv( "HOME" );
	if( k == "USERPROFILE" ) v = home ? home : "";
	else if( k == "APPDATA" || k == "LOCALAPPDATA" ) v = getenv( "XDG_CONFIG_HOME" ) ? getenv( "XDG_CONFIG_HOME" ) : std::string( home ? home : "" ) + "/.config";
	else if( k == "TEMP" || k == "TMP" ) v = getenv( "TMPDIR" ) ? getenv( "TMPDIR" ) : "/tmp";
	else if( const char* e = getenv( k.c_str() ) ) v = e;
	else return 0;
	std::wstring w = ls::Widen( v );
	if( !buf || n <= w.size() ) return (DWORD)w.size() + 1;
	wcscpy( buf, w.c_str() );
	return (DWORD)w.size();
}
BOOL MoveFileExW( const wchar_t* from, const wchar_t* to, DWORD flags )
{
	const std::string a = LsPathW( from ), b = LsPathW( to );
	struct stat st;
	if( !( flags & MOVEFILE_REPLACE_EXISTING ) && stat( b.c_str(), &st ) == 0 ) return FALSE;
	if( rename( a.c_str(), b.c_str() ) == 0 ) return TRUE;
	std::error_code ec;//other file system: copy + delete
	fs::copy_file( a, b, fs::copy_options::overwrite_existing, ec );
	if( ec ) return FALSE;
	unlink( a.c_str() );
	return TRUE;
}
BOOL CopyFileW( const wchar_t* from, const wchar_t* to, BOOL failIfExists )
{
	std::error_code ec;
	fs::copy_file( LsPathW( from ), LsPathW( to ), failIfExists ? fs::copy_options::none : fs::copy_options::overwrite_existing, ec );
	return !ec;
}
static DWORD Attr( const std::string& p )
{
	struct stat st;
	if( stat( p.c_str(), &st ) != 0 ) return INVALID_FILE_ATTRIBUTES;
	return S_ISDIR( st.st_mode ) ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
}
DWORD GetFileAttributesW( const wchar_t* p ) { return Attr( LsPathW( p ) ); }
DWORD GetFileAttributesA( const char* p ) { return Attr( LsPath( p ) ); }
static FILETIME Ft( int64_t unixSec )
{
	FILETIME f;
	f.dwLowDateTime  = (DWORD)( (uint64_t)unixSec & 0xFFFFFFFFu );
	f.dwHighDateTime = (DWORD)( (uint64_t)unixSec >> 32 );
	return f;
}
BOOL GetFileAttributesExW( const wchar_t* p, GET_FILEEX_INFO_LEVELS, WIN32_FILE_ATTRIBUTE_DATA* out )
{
	struct stat st;
	if( stat( LsPathW( p ).c_str(), &st ) != 0 ) return FALSE;
	memset( out, 0, sizeof( *out ) );
	out->dwFileAttributes = S_ISDIR( st.st_mode ) ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
	out->ftLastWriteTime  = Ft( st.st_mtime );
	out->ftCreationTime   = Ft( st.st_ctime );
	out->ftLastAccessTime = Ft( st.st_atime );
	out->nFileSizeLow     = (DWORD)( (uint64_t)st.st_size & 0xFFFFFFFFu );
	out->nFileSizeHigh    = (DWORD)( (uint64_t)st.st_size >> 32 );
	return TRUE;
}
DWORD GetTempPathW( DWORD n, wchar_t* buf )
{
	const char* t = getenv( "TMPDIR" );
	std::wstring w = ls::Widen( std::string( t && *t ? t : "/tmp" ) + "/" );
	if( n == 0 || !buf ) return (DWORD)w.size() + 1;
	wcsncpy( buf, w.c_str(), n - 1 );
	buf[ n - 1 ] = 0;
	return (DWORD)w.size();
}
FILE* _wfopen( const wchar_t* p, const wchar_t* mode ) { return __real_fopen( LsPathW( p ).c_str(), ls::Narrow( mode ).c_str() ); }

//---------------------------------------------------------------- text
int WideCharToMultiByte( UINT, DWORD, const wchar_t* w, int n, char* out, int outSize, const char*, BOOL* )
{
	if( !w ) return 0;
	if( n < 0 ) n = (int)wcslen( w ) + 1;
	std::string u = ls::Narrow( std::wstring( w, (size_t)n ) );
	if( !out || outSize <= 0 ) return (int)u.size();
	const int k = std::min( outSize, (int)u.size() );
	memcpy( out, u.data(), (size_t)k );
	return k;
}
int MultiByteToWideChar( UINT, DWORD, const char* s, int n, wchar_t* out, int outSize )
{
	if( !s ) return 0;
	if( n < 0 ) n = (int)strlen( s ) + 1;
	//plain UTF-8 decode (no path handling here, unlike ls::Widen)
	std::wstring w;
	for( int i = 0; i < n; )
	{
		uint32_t c = (uint8_t)s[ i ];
		int k      = c < 0x80 ? 1 : ( c >> 5 ) == 6 ? 2 : ( c >> 4 ) == 14 ? 3 : ( c >> 3 ) == 30 ? 4 : 1;
		if( k > 1 && i + k <= n )
		{
			c &= ( 0x7F >> k );
			for( int j = 1; j < k; ++j ) c = ( c << 6 ) | ( (uint8_t)s[ i + j ] & 0x3F );
		}
		else k = 1;
		w.push_back( (wchar_t)c );
		i += k;
	}
	if( !out || outSize <= 0 ) return (int)w.size();
	const int k = std::min( outSize, (int)w.size() );
	memcpy( out, w.data(), (size_t)k * sizeof( wchar_t ) );
	return k;
}

//---------------------------------------------------------------- time
void GetLocalTime( SYSTEMTIME* t )
{
	timeval tv;
	gettimeofday( &tv, nullptr );
	time_t s = tv.tv_sec;
	tm lt;
	localtime_r( &s, &lt );
	t->wYear = (WORD)( lt.tm_year + 1900 ); t->wMonth = (WORD)( lt.tm_mon + 1 ); t->wDayOfWeek = (WORD)lt.tm_wday;
	t->wDay = (WORD)lt.tm_mday; t->wHour = (WORD)lt.tm_hour; t->wMinute = (WORD)lt.tm_min; t->wSecond = (WORD)lt.tm_sec;
	t->wMilliseconds = (WORD)( tv.tv_usec / 1000 );
}
BOOL FileTimeToLocalFileTime( const FILETIME* in, FILETIME* out ) { *out = *in; return TRUE; }
BOOL FileTimeToSystemTime( const FILETIME* in, SYSTEMTIME* t )
{
	time_t s = (time_t)( ( (uint64_t)in->dwHighDateTime << 32 ) | in->dwLowDateTime );
	tm lt;
	localtime_r( &s, &lt );
	t->wYear = (WORD)( lt.tm_year + 1900 ); t->wMonth = (WORD)( lt.tm_mon + 1 ); t->wDayOfWeek = (WORD)lt.tm_wday;
	t->wDay = (WORD)lt.tm_mday; t->wHour = (WORD)lt.tm_hour; t->wMinute = (WORD)lt.tm_min; t->wSecond = (WORD)lt.tm_sec;
	t->wMilliseconds = 0;
	return TRUE;
}

//---------------------------------------------------------------- process / system
BOOL SetPriorityClass( HANDLE, DWORD cls ) { return setpriority( PRIO_PROCESS, 0, cls == ABOVE_NORMAL_PRIORITY_CLASS ? -5 : 0 ) == 0; }
BOOL GetProcessTimes( HANDLE, FILETIME* c, FILETIME* e, FILETIME* k, FILETIME* u )
{
	rusage ru{};
	if( getrusage( RUSAGE_SELF, &ru ) != 0 ) return FALSE;
	auto put = []( FILETIME* f, const timeval& tv ) {
		const uint64_t t = (uint64_t)tv.tv_sec * 10000000ull + (uint64_t)tv.tv_usec * 10ull;
		f->dwLowDateTime  = (DWORD)( t & 0xFFFFFFFFu );
		f->dwHighDateTime = (DWORD)( t >> 32 );
	};
	if( c ) *c = FILETIME{ 0, 0 };
	if( e ) *e = FILETIME{ 0, 0 };
	put( k, ru.ru_stime );
	put( u, ru.ru_utime );
	return TRUE;
}
void GetSystemInfo( SYSTEM_INFO* si )
{
	long n                   = sysconf( _SC_NPROCESSORS_ONLN );
	si->dwNumberOfProcessors = (DWORD)( n > 0 ? n : 1 );
}
DWORD PowerGetActiveScheme( void*, GUID** g )
{
	*g = (GUID*)calloc( 1, sizeof( GUID ) );
	return ERROR_SUCCESS;
}
DWORD PowerReadFriendlyName( void*, const GUID*, const GUID*, const GUID*, UCHAR* buf, DWORD* size )
{
	std::string gov;
	if( FILE* f = __real_fopen( "/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor", "r" ) )
	{
		char b[ 64 ] = {};
		if( fgets( b, sizeof( b ), f ) ) gov = b;
		fclose( f );
	}
	while( !gov.empty() && ( gov.back() == '\n' || gov.back() == ' ' ) ) gov.pop_back();
	if( gov.empty() ) return 1;
	gov = "CPU governor: " + gov;
	std::wstring w = ls::Widen( gov );
	const size_t bytes = ( w.size() + 1 ) * sizeof( wchar_t );
	if( !buf || !size || *size < bytes ) return 1;
	memcpy( buf, w.c_str(), bytes );
	*size = (DWORD)bytes;
	return ERROR_SUCCESS;
}

//---------------------------------------------------------------- threads + events
BOOL SetThreadPriority( HANDLE, int prio )
{
	//real-time scheduling needs rights (rtprio in limits.conf); without them the thread just keeps its priority
	if( prio >= THREAD_PRIORITY_TIME_CRITICAL )
	{
		sched_param sp{};
		sp.sched_priority = 10;
		return pthread_setschedparam( pthread_self(), SCHED_FIFO, &sp ) == 0;
	}
	sched_param sp{};
	return pthread_setschedparam( pthread_self(), SCHED_OTHER, &sp ) == 0;
}
namespace
{
struct LsEvent
{
	uint32_t magic = 0x45564e54;//'EVNT'
	std::mutex m;
	std::condition_variable cv;
	bool set = false, manual = false;
};
}//namespace
HANDLE CreateEventW( void*, BOOL manualReset, BOOL initialState, const wchar_t* )
{
	LsEvent* e = new LsEvent;
	e->manual  = manualReset != 0;
	e->set     = initialState != 0;
	return e;
}
BOOL SetEvent( HANDLE h )
{
	LsEvent* e = (LsEvent*)h;
	if( !e ) return FALSE;
	{
		std::lock_guard< std::mutex > lk( e->m );
		e->set = true;
	}
	if( e->manual ) e->cv.notify_all();
	else e->cv.notify_one();
	return TRUE;
}
BOOL ResetEvent( HANDLE h )
{
	LsEvent* e = (LsEvent*)h;
	if( !e ) return FALSE;
	std::lock_guard< std::mutex > lk( e->m );
	e->set = false;
	return TRUE;
}
DWORD WaitForSingleObject( HANDLE h, DWORD ms )
{
	LsEvent* e = (LsEvent*)h;
	if( !e ) { Sleep( ms == INFINITE ? 1 : ms ); return WAIT_TIMEOUT; }
	std::unique_lock< std::mutex > lk( e->m );
	bool ok = true;
	if( ms == INFINITE ) e->cv.wait( lk, [ e ] { return e->set; } );
	else ok = e->cv.wait_for( lk, std::chrono::milliseconds( ms ), [ e ] { return e->set; } );
	if( !ok ) return WAIT_TIMEOUT;
	if( !e->manual ) e->set = false;
	return WAIT_OBJECT_0;
}
BOOL CloseHandle( HANDLE h )
{
	LsEvent* e = (LsEvent*)h;
	if( !e || e == INVALID_HANDLE_VALUE || e->magic != 0x45564e54 ) return FALSE;
	delete e;
	return TRUE;
}

//---------------------------------------------------------------- helpers: programs, quoting
namespace ls
{
std::string LsFindProgram( const char* name )
{
	const char* path = getenv( "PATH" );
	std::string p    = path ? path : "/usr/bin:/bin";
	size_t a         = 0;
	while( a <= p.size() )
	{
		size_t b = p.find( ':', a );
		if( b == std::string::npos ) b = p.size();
		std::string f = p.substr( a, b - a ) + "/" + name;
		if( b > a && access( f.c_str(), X_OK ) == 0 ) return f;
		a = b + 1;
	}
	return "";
}
}//namespace ls
static std::string Quote( const std::string& s )
{
	std::string r = "'";
	for( char c : s )
	{
		if( c == '\'' ) r += "'\\''";
		else r += c;
	}
	return r + "'";
}
//runs a command line, returns stdout (trimmed of the final newline) and the exit code
static int Run( const std::string& cmd, std::string& out )
{
	out.clear();
	FILE* p = popen( cmd.c_str(), "r" );
	if( !p ) return -1;
	char buf[ 4096 ];
	size_t n;
	while( ( n = fread( buf, 1, sizeof( buf ), p ) ) > 0 ) out.append( buf, n );
	int st = pclose( p );
	while( !out.empty() && ( out.back() == '\n' || out.back() == '\r' ) ) out.pop_back();
	return WIFEXITED( st ) ? WEXITSTATUS( st ) : -1;
}

//---------------------------------------------------------------- message boxes
static std::string NoEsc( std::string s )
{
	//zenity --text uses Pango markup
	std::string r;
	for( char c : s )
	{
		if( c == '&' ) r += "&amp;";
		else if( c == '<' ) r += "&lt;";
		else if( c == '>' ) r += "&gt;";
		else r += c;
	}
	return r;
}
static int Box( const std::string& text, const std::string& title, UINT type )
{
	const UINT kind     = type & 0xF;
	const UINT icon     = type & 0xF0;
	const bool question = kind == MB_YESNOCANCEL || kind == MB_YESNO;
	std::string out;
	const bool de = ls::gLang == ls::kLangDe;
	if( !ls::LsFindProgram( "zenity" ).empty() )
	{
		std::string cmd = "zenity --no-wrap --title=" + Quote( title ) + " --text=" + Quote( NoEsc( text ) );
		if( question )
		{
			cmd += std::string( " --question --ok-label=" ) + ( de ? "Ja" : "Yes" ) + " --cancel-label=" + ( de ? "Nein" : "No" );
			if( kind == MB_YESNOCANCEL ) cmd += std::string( " --extra-button=" ) + ( de ? "Abbrechen" : "Cancel" );
			const int rc = Run( cmd + " 2>/dev/null", out );
			if( rc == 0 ) return IDYES;
			if( kind == MB_YESNOCANCEL && !out.empty() ) return IDCANCEL;//extra button prints its label
			if( kind == MB_YESNOCANCEL && rc != 1 ) return IDCANCEL;//window closed
			return IDNO;
		}
		cmd += icon == MB_ICONERROR ? " --error" : icon == MB_ICONWARNING ? " --warning" : " --info";
		Run( cmd + " 2>/dev/null", out );
		return IDOK;
	}
	if( !ls::LsFindProgram( "kdialog" ).empty() )
	{
		std::string cmd = "kdialog --title " + Quote( title ) + " ";
		if( question )
		{
			cmd += ( kind == MB_YESNOCANCEL ? "--yesnocancel " : "--yesno " ) + Quote( text );
			const int rc = Run( cmd + " 2>/dev/null", out );
			return rc == 0 ? IDYES : rc == 1 ? IDNO : IDCANCEL;
		}
		cmd += ( icon == MB_ICONERROR ? "--error " : "--msgbox " ) + Quote( text );
		Run( cmd + " 2>/dev/null", out );
		return IDOK;
	}
	fprintf( stderr, "[%s] %s\n", title.c_str(), text.c_str() );
	return question ? ( kind == MB_YESNOCANCEL ? IDCANCEL : IDNO ) : IDOK;
}
int MessageBoxW( HWND, const wchar_t* text, const wchar_t* title, UINT type ) { return Box( ls::Narrow( text ? text : L"" ), ls::Narrow( title ? title : L"" ), type ); }
int MessageBoxA( HWND, const char* text, const char* title, UINT type ) { return Box( text ? text : "", title ? title : "", type ); }

//---------------------------------------------------------------- file dialogs
struct Filter { std::string name; std::vector< std::string > pats; };
static std::vector< Filter > ParseFilter( const wchar_t* f )
{
	std::vector< Filter > r;
	if( !f ) return r;
	while( *f )
	{
		Filter x;
		x.name = ls::Narrow( f );
		f += wcslen( f ) + 1;
		if( !*f ) break;
		std::string p = ls::Narrow( f );
		f += wcslen( f ) + 1;
		size_t a = 0;
		while( a <= p.size() )
		{
			size_t b = p.find( ';', a );
			if( b == std::string::npos ) b = p.size();
			std::string one = p.substr( a, b - a );
			if( !one.empty() )
			{
				x.pats.push_back( one );
				//Linux file names are case sensitive: *.wav also finds *.WAV
				std::string up = one;
				for( char& c : up ) c = (char)toupper( (unsigned char)c );
				if( up != one ) x.pats.push_back( up );
			}
			a = b + 1;
		}
		r.push_back( x );
	}
	return r;
}
static BOOL FileDlg( OPENFILENAMEW* of, bool save )
{
	if( !of || !of->lpstrFile || of->nMaxFile == 0 ) return FALSE;
	const std::vector< Filter > flt = ParseFilter( of->lpstrFilter );
	std::string initial             = LsPathW( of->lpstrFile );
	if( !initial.empty() && initial[ 0 ] != '/' )
	{
		//just a name: start in the last folder or the home folder
		static std::string lastDir;
		const char* home = getenv( "HOME" );
		initial          = ( lastDir.empty() ? std::string( home ? home : "." ) : lastDir ) + "/" + initial;
	}
	std::string out;
	int rc = -1;
	if( !ls::LsFindProgram( "zenity" ).empty() )
	{
		std::string cmd = "zenity --file-selection";
		if( save ) cmd += " --save --confirm-overwrite";
		if( of->lpstrTitle ) cmd += " --title=" + Quote( ls::Narrow( of->lpstrTitle ) );
		if( !initial.empty() ) cmd += " --filename=" + Quote( initial );
		for( const Filter& f : flt )
		{
			std::string s = f.name + " |";
			for( auto& p : f.pats ) s += " " + p;
			cmd += " --file-filter=" + Quote( s );
		}
		rc = Run( cmd + " 2>/dev/null", out );
	}
	else if( !ls::LsFindProgram( "kdialog" ).empty() )
	{
		std::string cmd = std::string( "kdialog " ) + ( save ? "--getsavefilename " : "--getopenfilename " );
		cmd += Quote( initial.empty() ? std::string( getenv( "HOME" ) ? getenv( "HOME" ) : "." ) : initial );
		std::string fs;
		for( const Filter& f : flt )
		{
			if( !fs.empty() ) fs += "\n";
			std::string pats;
			for( auto& p : f.pats ) pats += ( pats.empty() ? "" : " " ) + p;
			std::string name = f.name;
			size_t br        = name.find( " (" );
			if( br != std::string::npos ) name = name.substr( 0, br );
			fs += pats + "|" + name;
		}
		if( !fs.empty() ) cmd += " " + Quote( fs );
		rc = Run( cmd + " 2>/dev/null", out );
	}
	else
	{
		MessageBoxA( nullptr, ls::gLang == ls::kLangDe ? "Für Dateidialoge wird zenity oder kdialog benötigt (z. B. sudo apt install zenity)." : "File dialogs need zenity or kdialog (e.g. sudo apt install zenity).", "LightStage", MB_ICONERROR );
		return FALSE;
	}
	if( rc != 0 || out.empty() ) return FALSE;
	//save: append the default extension when the name has none
	if( save && of->lpstrDefExt && *of->lpstrDefExt )
	{
		const std::string name = ls::FileName( out );
		if( name.find( '.' ) == std::string::npos ) out += "." + ls::Narrow( of->lpstrDefExt );
	}
	if( ( of->Flags & OFN_FILEMUSTEXIST ) && Attr( out ) == INVALID_FILE_ATTRIBUTES ) return FALSE;
	std::wstring w = ls::Widen( out );
	if( w.size() + 1 > of->nMaxFile ) return FALSE;
	wcscpy( of->lpstrFile, w.c_str() );
	return TRUE;
}
BOOL GetOpenFileNameW( OPENFILENAMEW* of ) { return FileDlg( of, false ); }
BOOL GetSaveFileNameW( OPENFILENAMEW* of ) { return FileDlg( of, true ); }

//---------------------------------------------------------------- cursor, shell, folders
static GLFWwindow* g_win = nullptr;
namespace ls
{
void LsSetWindow( void* w ) { g_win = (GLFWwindow*)w; }
std::string LsDocumentsDir()
{
	std::string out;
	if( !LsFindProgram( "xdg-user-dir" ).empty() && Run( "xdg-user-dir DOCUMENTS 2>/dev/null", out ) == 0 && !out.empty() ) return out;
	const char* home = getenv( "HOME" );
	return std::string( home ? home : "." ) + "/Documents";
}
}//namespace ls
BOOL GetCursorPos( POINT* p )
{
	if( !g_win || !p ) return FALSE;
	double x = 0, y = 0;
	glfwGetCursorPos( g_win, &x, &y );
	//window coordinates -> framebuffer pixels (the UI works in pixels)
	int ww = 1, wh = 1, fw = 1, fh = 1;
	glfwGetWindowSize( g_win, &ww, &wh );
	glfwGetFramebufferSize( g_win, &fw, &fh );
	p->x = (LONG)( x * fw / std::max( 1, ww ) );
	p->y = (LONG)( y * fh / std::max( 1, wh ) );
	return TRUE;
}
HANDLE ShellExecuteA( HWND, const char*, const char* file, const char*, const char*, int )
{
	if( !file ) return nullptr;
	std::string cmd = "xdg-open " + Quote( file ) + " >/dev/null 2>&1 &";
	if( system( cmd.c_str() ) != 0 ) return nullptr;
	return (HANDLE)(intptr_t)33;
}
#endif

// lightstage-mcp: MCP server (stdio, JSON-RPC 2.0) for LightStage's AI / remote control API (PLAN_KI_API.md section 4).
// A thin translator: every command of GET /api/v1/commands becomes an MCP tool ("show.get" -> "show_get"),
// tools/call goes to POST /api/v1/call on 127.0.0.1. It changes nothing by itself and needs no files besides
// LightStage's settings.json (port + token). New commands in LightStage appear here without a new build.
//
// Set-up (Help > Connect AI... in LightStage shows the lines to copy):
//   Claude Code:     claude mcp add lightstage -- "C:\...\lightstage-mcp.exe"
//   Claude Desktop:  "mcpServers": { "lightstage": { "command": "C:\\...\\lightstage-mcp.exe" } }
// Options: --settings <settings.json>   --port <n>   environment LIGHTSTAGE_TOKEN / LIGHTSTAGE_PORT
// stdout carries only protocol messages; diagnostics go to stderr.
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <wincrypt.h>
#include <fcntl.h>
#include <io.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#include <climits>
typedef int SOCKET;
#define INVALID_SOCKET ( -1 )
#define closesocket close
#endif
#include "../json.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

using namespace ls;

namespace
{
const char* kVersion = "2.3";
int g_port           = 8080;
bool g_portArg       = false;//--port wins over settings.json
std::string g_token;
std::string g_settings;//path of settings.json
Json g_commands;       //cache of GET /api/v1/commands


//---------------------------------------------------------------- settings.json -> port + token
std::vector< uint8_t > B64Dec( const std::string& s )
{
	std::vector< uint8_t > r;
	int val = 0, bits = -8;
	for( unsigned char c : s )
	{
		int d = c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52 : c == '+' ? 62 : c == '/' ? 63 : -1;
		if( d < 0 ) continue;
		val = ( val << 6 ) | d;
		bits += 6;
		if( bits >= 0 )
		{
			r.push_back( (uint8_t)( ( val >> bits ) & 255 ) );
			bits -= 8;
		}
	}
	return r;
}
std::string Unprotect( const std::string& s )//same format as LightStage (ScanProtectKey)
{
	if( s.rfind( "plain:", 0 ) == 0 ) return s.substr( 6 );
#ifdef _WIN32
	if( s.rfind( "dpapi:", 0 ) == 0 )
	{
		std::vector< uint8_t > v = B64Dec( s.substr( 6 ) );
		DATA_BLOB in{ (DWORD)v.size(), v.data() }, out{};
		if( CryptUnprotectData( &in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out ) )
		{
			std::string k( (char*)out.pbData, out.cbData );
			LocalFree( out.pbData );
			return k;
		}
	}
#endif
	return "";
}
std::string ExeDir()
{
#ifdef _WIN32
	wchar_t w[ MAX_PATH ];
	DWORD n = GetModuleFileNameW( nullptr, w, MAX_PATH );
	std::wstring p( w, n );
	p = p.substr( 0, p.find_last_of( L"\\/" ) );
	int len = WideCharToMultiByte( CP_UTF8, 0, p.c_str(), (int)p.size(), nullptr, 0, nullptr, nullptr );
	std::string r( len, 0 );
	WideCharToMultiByte( CP_UTF8, 0, p.c_str(), (int)p.size(), &r[ 0 ], len, nullptr, nullptr );
	return r;
#else
	char b[ PATH_MAX ];
	ssize_t n = readlink( "/proc/self/exe", b, sizeof( b ) - 1 );
	std::string p = n > 0 ? std::string( b, n ) : std::string( "." );
	return p.substr( 0, p.find_last_of( '/' ) );
#endif
}
bool ReadAll( const std::string& path, std::string& out )
{
#ifdef _WIN32
	int len = MultiByteToWideChar( CP_UTF8, 0, path.c_str(), (int)path.size(), nullptr, 0 );
	std::wstring w( len, 0 );
	MultiByteToWideChar( CP_UTF8, 0, path.c_str(), (int)path.size(), &w[ 0 ], len );
	FILE* f = _wfopen( w.c_str(), L"rb" );
#else
	FILE* f = fopen( path.c_str(), "rb" );
#endif
	if( !f ) return false;
	char b[ 4096 ];
	size_t n;
	out.clear();
	while( ( n = fread( b, 1, sizeof( b ), f ) ) > 0 ) out.append( b, n );
	fclose( f );
	return true;
}
//read again before every call: the token may have been renewed, the port changed
void LoadSettings()
{
	std::string txt;
	Json j;
	if( ReadAll( g_settings, txt ) && ParseJson( txt, j ) )
	{
		if( !g_portArg && !getenv( "LIGHTSTAGE_PORT" ) && j[ "apiPort" ].IsNum() ) g_port = j[ "apiPort" ].I();
		if( !getenv( "LIGHTSTAGE_TOKEN" ) ) g_token = Unprotect( j[ "apiToken" ].Str() );
	}
	if( const char* t = getenv( "LIGHTSTAGE_TOKEN" ) ) g_token = t;
	if( const char* p = getenv( "LIGHTSTAGE_PORT" ); p && !g_portArg ) g_port = atoi( p );
}

//---------------------------------------------------------------- HTTP to LightStage (127.0.0.1 only)
bool Http( const std::string& method, const std::string& path, const std::string& body, int& status, std::string& resp, std::string& err )
{
	SOCKET s = socket( AF_INET, SOCK_STREAM, IPPROTO_TCP );
	if( s == INVALID_SOCKET ) { err = "no network"; return false; }
#ifdef _WIN32
	DWORD tmo = 15000;
	setsockopt( s, SOL_SOCKET, SO_RCVTIMEO, (const char*)&tmo, sizeof( tmo ) );
#else
	timeval tv{ 15, 0 };
	setsockopt( s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof( tv ) );
#endif
	sockaddr_in a{};
	a.sin_family      = AF_INET;
	a.sin_port        = htons( (unsigned short)g_port );
	a.sin_addr.s_addr = htonl( INADDR_LOOPBACK );
	if( connect( s, (sockaddr*)&a, sizeof( a ) ) != 0 )
	{
		closesocket( s );
		err = "LightStage is not reachable on 127.0.0.1:" + std::to_string( g_port ) +
		      ". Start LightStage and switch on \"API aktiv\" (tab Ausgang / Interface, section KI-/Fernsteuerungs-API).";
		return false;
	}
	std::string req = method + " " + path + " HTTP/1.1\r\nHost: 127.0.0.1:" + std::to_string( g_port ) + "\r\nAuthorization: Bearer " + g_token +
	                  "\r\nX-LS-Client: MCP\r\nContent-Type: application/json\r\nContent-Length: " + std::to_string( body.size() ) + "\r\nConnection: close\r\n\r\n" + body;
	size_t sent = 0;
	while( sent < req.size() )
	{
		int k = send( s, req.data() + sent, (int)( req.size() - sent ), 0 );
		if( k <= 0 ) break;
		sent += (size_t)k;
	}
	std::string all;
	char b[ 16384 ];
	int n;
	while( ( n = recv( s, b, sizeof( b ), 0 ) ) > 0 ) all.append( b, n );
	closesocket( s );
	const size_t he = all.find( "\r\n\r\n" );
	if( all.compare( 0, 9, "HTTP/1.1 " ) != 0 || he == std::string::npos ) { err = "no answer from LightStage"; return false; }
	status = atoi( all.c_str() + 9 );
	resp   = all.substr( he + 4 );
	return true;
}
//a JSON answer of the API, or an error text for the AI
bool Api( const std::string& method, const std::string& path, const Json& body, Json& out, std::string& err )
{
	LoadSettings();
	int status = 0;
	std::string resp;
	if( !Http( method, path, body.IsNull() ? std::string() : WriteJson( body, false ), status, resp, err ) ) return false;
	if( !ParseJson( resp, out ) ) { err = "LightStage sent no JSON (HTTP " + std::to_string( status ) + ")"; return false; }
	if( status == 401 ) { err = "LightStage refused the token: copy it again in LightStage (\"Token kopieren\") or restart this MCP server. " + out[ "error" ][ "message" ].Str(); return false; }
	return true;
}

//---------------------------------------------------------------- MCP
void Send( const Json& msg )//one message per line on stdout
{
	const std::string s = WriteJson( msg, false );
	fwrite( s.data(), 1, s.size(), stdout );
	fputc( '\n', stdout );
	fflush( stdout );
}
std::string ToolName( const std::string& cmd )//"show.get" -> "show_get" (MCP: [a-zA-Z0-9_-])
{
	std::string r = cmd;
	for( auto& c : r )
		if( c == '.' ) c = '_';
	return r;
}
std::string CmdName( const std::string& tool )
{
	if( !g_commands.IsObj() ) return "";
	for( auto& c : g_commands[ "commands" ].a )
		if( ToolName( c[ "name" ].Str() ) == tool ) return c[ "name" ].Str();
	return "";
}
bool LoadCommands( std::string& err )
{
	Json j;
	if( !Api( "GET", "/api/v1/commands", Json(), j, err ) ) return false;
	if( !j[ "commands" ].IsArr() ) { err = "unexpected command list"; return false; }
	g_commands = j;
	return true;
}
Json TextContent( const std::string& t )
{
	Json c = Json::Obj();
	c.Set( "type", "text" );
	c.Set( "text", t );
	return c;
}
Json ToolError( const std::string& t )
{
	Json r = Json::Obj();
	Json a = Json::Arr();
	a.Push( TextContent( t ) );
	r.Set( "content", a );
	r.Set( "isError", true );
	return r;
}
Json ToolsList()
{
	Json tools = Json::Arr();
	std::string err;
	if( !LoadCommands( err ) )
	{
		//LightStage not running: one tool that explains how to connect (the list refreshes on the next request)
		Json t = Json::Obj();
		t.Set( "name", "connect_help" );
		t.Set( "description", "LightStage is not connected: " + err );
		Json s = Json::Obj();
		s.Set( "type", "object" );
		t.Set( "inputSchema", s );
		tools.Push( t );
	}
	else
	{
		for( auto& c : g_commands[ "commands" ].a )
		{
			Json t           = Json::Obj();
			std::string desc = c[ "summary" ].Str();
			if( c[ "live" ].B() ) desc += " [LIVE: needs \"KI darf live schalten\" in LightStage]";
			else if( c[ "liveIfOutput" ].B() ) desc += " [LIVE while DMX output runs: then needs \"KI darf live schalten\"]";
			t.Set( "name", ToolName( c[ "name" ].Str() ) );
			t.Set( "description", desc );
			t.Set( "inputSchema", c[ "params" ] );
			Json an = Json::Obj();
			an.Set( "readOnlyHint", !c[ "changes" ].B() && !c[ "live" ].B() && !c[ "liveIfOutput" ].B() && c[ "name" ].Str().rfind( "show.save", 0 ) != 0 && c[ "name" ].Str() != "undo" && c[ "name" ].Str() != "redo" );
			an.Set( "openWorldHint", false );
			t.Set( "annotations", an );
			tools.Push( t );
		}
		//several commands as one undo step
		Json t = Json::Obj();
		t.Set( "name", "batch" );
		t.Set( "description", "Run several LightStage commands in a row as ONE undo step (stops at the first error). calls: [{\"cmd\":\"truss.add\",\"args\":{...}}, ...] with the command names in dot form (truss.add, patch.add, ...). label: name of the undo step." );
		Json s = Json::Obj(), p = Json::Obj(), calls = Json::Obj(), item = Json::Obj(), label = Json::Obj(), req = Json::Arr();
		s.Set( "type", "object" );
		calls.Set( "type", "array" );
		item.Set( "type", "object" );
		calls.Set( "items", item );
		calls.Set( "description", "Commands: {\"cmd\": \"patch.add\", \"args\": {...}}" );
		label.Set( "type", "string" );
		label.Set( "description", "Undo step name, e.g. \"Rig vorne\"" );
		p.Set( "calls", calls );
		p.Set( "label", label );
		s.Set( "properties", p );
		req.Push( "calls" );
		s.Set( "required", req );
		t.Set( "inputSchema", s );
		tools.Push( t );
	}
	Json r = Json::Obj();
	r.Set( "tools", tools );
	return r;
}
Json ToolsCall( const Json& params )
{
	const std::string tool = params[ "name" ].Str();
	const Json& args       = params[ "arguments" ];
	std::string err;
	if( tool == "connect_help" )
	{
		if( LoadCommands( err ) )
		{
			Json n = Json::Obj();
			n.Set( "jsonrpc", "2.0" );
			n.Set( "method", "notifications/tools/list_changed" );
			Send( n );
			Json r = Json::Obj(), a = Json::Arr();
			a.Push( TextContent( "LightStage is connected now: " + std::to_string( g_commands[ "commands" ].Size() ) + " tools are available (the tool list was refreshed)." ) );
			r.Set( "content", a );
			return r;
		}
		return ToolError( err );
	}
	Json body = Json::Obj(), ans;
	std::string path;
	if( tool == "batch" )
	{
		path = "/api/v1/batch";
		body.Set( "calls", args[ "calls" ] );
		body.Set( "label", args[ "label" ].Str() );
	}
	else
	{
		std::string cmd = CmdName( tool );
		if( cmd.empty() && LoadCommands( err ) ) cmd = CmdName( tool );
		if( cmd.empty() ) return ToolError( err.empty() ? "unknown tool " + tool : err );
		path = "/api/v1/call";
		body.Set( "cmd", cmd );
		body.Set( "args", args.IsObj() ? args : Json::Obj() );
	}
	if( !Api( "POST", path, body, ans, err ) ) return ToolError( err );
	if( !ans[ "ok" ].B() )
	{
		std::string t = ans[ "error" ][ "code" ].Str() + ": " + ans[ "error" ][ "message" ].Str();
		if( ans.Find( "done" ) ) t += " (" + std::to_string( ans[ "done" ].I() ) + " calls done before)";
		return ToolError( t );
	}
	Json r       = Json::Obj();
	Json content = Json::Arr();
	Json res     = tool == "batch" ? ans[ "results" ] : ans[ "result" ];
	//pictures as image content, the rest as JSON text
	if( res.IsObj() && res[ "image" ].IsStr() && res[ "mimeType" ].IsStr() )
	{
		Json img = Json::Obj();
		img.Set( "type", "image" );
		img.Set( "data", res[ "image" ].Str() );
		img.Set( "mimeType", res[ "mimeType" ].Str() );
		content.Push( img );
		Json rest = Json::Obj();
		for( auto& kv : res.o )
			if( kv.first != "image" ) rest.Set( kv.first, kv.second );
		content.Push( TextContent( WriteJson( rest, false ) ) );
	}
	else
		content.Push( TextContent( WriteJson( res, false ) ) );
	r.Set( "content", content );
	return r;
}

void Reply( const Json& id, const Json& result )
{
	Json m = Json::Obj();
	m.Set( "jsonrpc", "2.0" );
	m.Set( "id", id );
	m.Set( "result", result );
	Send( m );
}
void ReplyError( const Json& id, int code, const std::string& msg )
{
	Json e = Json::Obj();
	e.Set( "code", code );
	e.Set( "message", msg );
	Json m = Json::Obj();
	m.Set( "jsonrpc", "2.0" );
	m.Set( "id", id );
	m.Set( "error", e );
	Send( m );
}
const char* kInstructions =
    "LightStage is a DMX lighting visualizer. Workflow: call show_get first (and stage_get for coordinates), find fixture types with library_search, "
    "build with patch_add / truss_add / group_add (or several at once with batch = one undo step), make looks with programmer_set and snapshot_record, "
    "put them into the cue list with cue_add, check the result with view_focus + view_screenshot, then show_save. Everything you change can be undone "
    "with undo. Commands marked LIVE only work when the user allowed it in LightStage.";

void Handle( const Json& m )
{
	const std::string method = m[ "method" ].Str();
	const Json* id           = m.Find( "id" );
	if( !id ) return;//notification (notifications/initialized, cancelled): nothing to answer
	if( method == "initialize" )
	{
		Json r = Json::Obj();
		//answer with the client's version (the subset used here is the same in all versions so far)
		const std::string want = m[ "params" ][ "protocolVersion" ].Str();
		r.Set( "protocolVersion", want.empty() ? std::string( "2025-06-18" ) : want );
		Json caps = Json::Obj(), tools = Json::Obj();
		tools.Set( "listChanged", true );//LightStage started later: the real tools are announced then
		caps.Set( "tools", tools );
		r.Set( "capabilities", caps );
		Json info = Json::Obj();
		info.Set( "name", "lightstage" );
		info.Set( "title", "LightStage" );
		info.Set( "version", kVersion );
		r.Set( "serverInfo", info );
		r.Set( "instructions", kInstructions );
		Reply( *id, r );
	}
	else if( method == "ping" )
		Reply( *id, Json::Obj() );
	else if( method == "tools/list" )
		Reply( *id, ToolsList() );
	else if( method == "tools/call" )
		Reply( *id, ToolsCall( m[ "params" ] ) );
	else if( method == "resources/list" || method == "prompts/list" )
	{
		Json r = Json::Obj();
		r.Set( method == "resources/list" ? "resources" : "prompts", Json::Arr() );
		Reply( *id, r );
	}
	else
		ReplyError( *id, -32601, "method not found: " + method );
}
}//namespace

int main( int argc, char** argv )
{
#ifdef _WIN32
	WSADATA wd;
	WSAStartup( MAKEWORD( 2, 2 ), &wd );
	_setmode( _fileno( stdout ), _O_BINARY );//no \r\n translation in the protocol
	_setmode( _fileno( stdin ), _O_BINARY );
#endif
#ifdef _WIN32
	g_settings = ExeDir() + "\\settings.json";
#else
	g_settings = ExeDir() + "/settings.json";
#endif
	for( int i = 1; i < argc; ++i )
	{
		const std::string a = argv[ i ];
		if( a == "--settings" && i + 1 < argc ) g_settings = argv[ ++i ];
		else if( a == "--port" && i + 1 < argc ) { g_port = atoi( argv[ ++i ] ); g_portArg = true; }
		else if( a == "--version" ) { printf( "lightstage-mcp %s\n", kVersion ); return 0; }
		else if( a == "--check" )
		{
			//for the set-up: is LightStage reachable with this token?
			std::string err;
			if( !LoadCommands( err ) ) { fprintf( stderr, "%s\n", err.c_str() ); return 1; }
			printf( "LightStage reachable on 127.0.0.1:%d, %d commands\n", g_port, (int)g_commands[ "commands" ].Size() );
			return 0;
		}
	}
	fprintf( stderr, "lightstage-mcp %s: settings %s\n", kVersion, g_settings.c_str() );
	fflush( stderr );
	std::string line;
	while( std::getline( std::cin, line ) )
	{
		if( !line.empty() && line.back() == '\r' ) line.pop_back();
		if( line.empty() ) continue;
		Json m;
		if( !ParseJson( line, m ) || !m.IsObj() )
		{
			ReplyError( Json(), -32700, "parse error" );
			continue;
		}
		Handle( m );
	}
	return 0;
}

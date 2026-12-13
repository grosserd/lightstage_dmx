// 2.3 web server for the control API (see websrv.h)
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#else
#include "platform/win32_compat.h"
#endif
#include "websrv.h"
#include "common.h"
#include <chrono>
#include <cstring>

namespace ls
{
namespace
{
std::string Lower( std::string s )
{
	for( auto& c : s )
		if( c >= 'A' && c <= 'Z' ) c = char( c - 'A' + 'a' );
	return s;
}
std::string Trim( const std::string& s )
{
	size_t a = s.find_first_not_of( " \t" ), b = s.find_last_not_of( " \t\r" );
	return a == std::string::npos ? std::string() : s.substr( a, b - a + 1 );
}
//compares without leaking the position of the first difference through the time taken
bool SameSecret( const std::string& a, const std::string& b )
{
	if( a.empty() || a.size() != b.size() ) return false;
	unsigned char d = 0;
	for( size_t i = 0; i < a.size(); ++i ) d |= (unsigned char)( a[ i ] ^ b[ i ] );
	return d == 0;
}
void SendAll( SOCKET c, const std::string& s )
{
	size_t sent = 0;
	while( sent < s.size() )
	{
		int k = send( c, s.data() + sent, (int)( s.size() - sent ), 0 );
		if( k <= 0 ) return;
		sent += (size_t)k;
	}
}
void Reply( SOCKET c, int code, const std::string& body )
{
	const char* reason = code == 200 ? "OK" : code == 400 ? "Bad Request" : code == 401 ? "Unauthorized" : code == 403 ? "Forbidden" : code == 404 ? "Not Found" : code == 405 ? "Method Not Allowed" : code == 413 ? "Payload Too Large" : code == 503 ? "Service Unavailable" : "Error";
	//no Access-Control-Allow-Origin: web pages in a browser must not reach this API
	std::string h = "HTTP/1.1 " + std::to_string( code ) + " " + reason + "\r\nContent-Type: application/json; charset=utf-8\r\nContent-Length: " + std::to_string( body.size() ) +
	                "\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n";
	SendAll( c, h + body );
}
std::string ErrBody( const char* code, const std::string& msg )
{
	Json e = Json::Obj();
	e.Set( "code", code );
	e.Set( "message", msg );
	Json r = Json::Obj();
	r.Set( "ok", false );
	r.Set( "error", e );
	return WriteJson( r, false );
}
}//namespace

bool WebServer::Start( int port, const std::string& token, const std::string& commandsJson, std::string* err, bool wait )
{
	Stop();
	error.clear();
	{
		std::lock_guard< std::mutex > l( tokMx_ );
		token_    = token;
		commands_ = commandsJson;
	}
	WSADATA wd;
	WSAStartup( MAKEWORD( 2, 2 ), &wd );
	SOCKET l = socket( AF_INET, SOCK_STREAM, IPPROTO_TCP );
	if( l == INVALID_SOCKET )
	{
		error = "network not available";
		if( err ) *err = error;
		return false;
	}
#ifdef _WIN32
	BOOL ex = TRUE;//no other program may bind the same port and read the requests
	setsockopt( l, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (const char*)&ex, sizeof( ex ) );
#endif
	listen_ = (uintptr_t)l;
	port_   = port;
	ready_  = false;
	failed_ = false;
	run_    = true;
	th_     = std::thread( [ this, l, port ] {
        sockaddr_in a{};
        a.sin_family      = AF_INET;
        a.sin_port        = htons( (u_short)port );
        a.sin_addr.s_addr = htonl( INADDR_LOOPBACK );//this computer only (2.3)
        if( bind( l, (sockaddr*)&a, sizeof( a ) ) != 0 || listen( l, 8 ) != 0 )
        {
            if( run_ ) error = "port " + std::to_string( port ) + " is busy";
            failed_ = true;
            return;
        }
        ready_ = true;
        Log( "api: http on 127.0.0.1:%d", port );
        Loop();
	} );
	if( wait )
	{
		while( !ready_ && !failed_ ) Sleep( 5 );
		if( failed_ )
		{
			if( err ) *err = error;
			Stop();
			return false;
		}
	}
	return true;
}

void WebServer::Stop()
{
	if( !run_ && listen_ == ~(uintptr_t)0 && !th_.joinable() ) return;
	run_ = false;
	qCv_.notify_all();//a request waiting for the UI thread gives up
	const uintptr_t l = listen_.exchange( ~(uintptr_t)0 );
	if( l != ~(uintptr_t)0 ) closesocket( (SOCKET)l );
	if( th_.joinable() ) th_.join();
	{
		std::lock_guard< std::mutex > g( qMx_ );
		queue_.clear();
	}
	port_   = 0;
	ready_  = false;
	failed_ = false;
}

void WebServer::SetToken( const std::string& t )
{
	std::lock_guard< std::mutex > l( tokMx_ );
	token_ = t;
}

void WebServer::Loop()
{
	while( run_ )
	{
		const uintptr_t lv = listen_;
		if( lv == ~(uintptr_t)0 ) break;
		fd_set rs;
		FD_ZERO( &rs );
		FD_SET( (SOCKET)lv, &rs );
		timeval tv{ 0, 200000 };
		if( select( (int)( (SOCKET)lv + 1 ), &rs, nullptr, nullptr, &tv ) <= 0 ) continue;
		sockaddr_in peer{};
		socklen_t plen = sizeof( peer );
		SOCKET c       = accept( (SOCKET)lv, (sockaddr*)&peer, &plen );
		if( c == INVALID_SOCKET ) continue;
		DWORD tmo = 2000;
#ifdef _WIN32
		setsockopt( c, SOL_SOCKET, SO_RCVTIMEO, (const char*)&tmo, sizeof( tmo ) );
		setsockopt( c, SOL_SOCKET, SO_SNDTIMEO, (const char*)&tmo, sizeof( tmo ) );
#else
		LsSetSockTimeout( c, SO_RCVTIMEO, tmo );
		LsSetSockTimeout( c, SO_SNDTIMEO, tmo );
#endif
		Serve( (uintptr_t)c, ntohl( peer.sin_addr.s_addr ) );
		closesocket( c );
	}
}

void WebServer::Serve( uintptr_t sock, uint32_t peerIp )
{
	SOCKET c = (SOCKET)sock;
	++requests;
	auto reject = [ & ]( int code, const char* ecode, const std::string& msg ) {
		++rejected;
		Reply( c, code, ErrBody( ecode, msg ) );
	};
	if( ( peerIp >> 24 ) != 127 ) return reject( 403, "forbidden", "only this computer may use the API" );
	//---- header
	std::string req;
	char buf[ 4096 ];
	size_t hdrEnd = std::string::npos;
	while( hdrEnd == std::string::npos )
	{
		int n = recv( c, buf, sizeof( buf ), 0 );
		if( n <= 0 ) return;
		req.append( buf, (size_t)n );
		hdrEnd = req.find( "\r\n\r\n" );
		if( hdrEnd == std::string::npos && req.size() > kMaxHeader ) return reject( 400, "bad_request", "header too large" );
	}
	size_t lineEnd           = req.find( "\r\n" );
	const std::string first  = req.substr( 0, lineEnd );
	const size_t sp1         = first.find( ' ' ), sp2 = first.find( ' ', sp1 + 1 );
	if( sp1 == std::string::npos || sp2 == std::string::npos ) return reject( 400, "bad_request", "bad request line" );
	const std::string method = first.substr( 0, sp1 );
	std::string path         = first.substr( sp1 + 1, sp2 - sp1 - 1 );
	if( size_t q = path.find( '?' ); q != std::string::npos ) path.resize( q );
	std::string auth, origin, host, client;
	long long length = 0;
	for( size_t p = lineEnd + 2; p < hdrEnd; )
	{
		size_t e = req.find( "\r\n", p );
		if( e == std::string::npos || e > hdrEnd ) e = hdrEnd;
		const std::string line = req.substr( p, e - p );
		p                      = e + 2;
		const size_t colon     = line.find( ':' );
		if( colon == std::string::npos ) continue;
		const std::string k = Lower( Trim( line.substr( 0, colon ) ) ), v = Trim( line.substr( colon + 1 ) );
		if( k == "content-length" ) length = atoll( v.c_str() );
		else if( k == "authorization" ) auth = v;
		else if( k == "origin" ) origin = v;
		else if( k == "host" ) host = Lower( v );
		else if( k == "x-ls-client" ) client = v;
	}
	//---- who may ask
	//a browser always sends Origin with cross-site requests: web pages are turned away
	if( !origin.empty() ) return reject( 403, "forbidden", "requests from web pages are not allowed" );
	//DNS rebinding: a foreign host name that points to 127.0.0.1
	{
		std::string h = host;
		if( size_t col = h.rfind( ':' ); col != std::string::npos && h.find( ']' ) == std::string::npos ) h.resize( col );
		if( !h.empty() && h != "127.0.0.1" && h != "localhost" ) return reject( 403, "forbidden", "host '" + host + "' not allowed" );
	}
	{
		std::string tok;
		{
			std::lock_guard< std::mutex > l( tokMx_ );
			tok = token_;
		}
		const std::string want = "Bearer " + tok;
		if( tok.empty() || !SameSecret( auth, want ) ) return reject( 401, "unauthorized", "missing or wrong token (LightStage: tab Output / Interface, section AI / remote API: copy token)" );
	}
	std::string cl;
	for( char ch : client )
		if( (unsigned char)ch >= 32 && ch != 127 && cl.size() < 40 ) cl += ch;
	if( cl.empty() ) cl = "client";
	//---- routes
	if( method == "GET" )
	{
		if( path == "/api/v1/ping" ) return Reply( c, 200, "{\"ok\":true,\"app\":\"LightStage\",\"protocol\":1}" );
		if( path == "/api/v1/commands" )
		{
			std::string body;
			{
				std::lock_guard< std::mutex > l( tokMx_ );
				body = commands_;
			}
			return Reply( c, 200, body );
		}
		return reject( 404, "not_found", "unknown path " + path );
	}
	if( method != "POST" ) return reject( 405, "bad_request", "use GET or POST" );
	if( path != "/api/v1/call" && path != "/api/v1/batch" ) return reject( 404, "not_found", "unknown path " + path );
	if( length < 0 || (size_t)length > kMaxBody ) return reject( 413, "too_large", "body larger than 1 MB" );
	std::string body = req.substr( hdrEnd + 4 );
	while( body.size() < (size_t)length )
	{
		int n = recv( c, buf, sizeof( buf ), 0 );
		if( n <= 0 ) return;
		body.append( buf, (size_t)n );
	}
	body.resize( (size_t)length );
	Json j;
	std::string perr;
	if( !ParseJson( body, j, &perr ) ) return reject( 400, "bad_json", "body is not valid JSON: " + perr );
	bool timedOut = false;
	Json ans      = Submit( path, j, cl, timedOut );
	if( timedOut ) return reject( 503, "busy", "LightStage did not answer in time (busy or closing)" );
	Reply( c, 200, WriteJson( ans, false ) );
}

Json WebServer::Submit( const std::string& path, const Json& body, const std::string& client, bool& timedOut )
{
	auto job    = std::make_shared< Job >();
	job->path   = path;
	job->body   = body;
	job->client = client;
	std::unique_lock< std::mutex > l( qMx_ );
	queue_.push_back( job );
	const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds( kWaitMs );
	qCv_.wait_until( l, until, [ & ] { return job->state == 2 || !run_; } );
	if( job->state == 2 ) return job->answer;
	//not taken yet: give it up (it will not run later). Already running: wait for the end.
	int expect = 0;
	if( job->state.compare_exchange_strong( expect, 3 ) || !run_ )
	{
		for( auto it = queue_.begin(); it != queue_.end(); ++it )
			if( *it == job ) { queue_.erase( it ); break; }
		timedOut = true;
		return Json();
	}
	qCv_.wait( l, [ & ] { return job->state == 2 || !run_; } );
	if( job->state == 2 ) return job->answer;
	timedOut = true;
	return Json();
}

bool WebServer::Pending()
{
	std::lock_guard< std::mutex > l( qMx_ );
	return !queue_.empty();
}

void WebServer::Pump( const Handler& h )
{
	std::deque< std::shared_ptr< Job > > jobs;
	{
		std::lock_guard< std::mutex > l( qMx_ );
		jobs.swap( queue_ );
	}
	for( auto& j : jobs )
	{
		int expect = 0;
		if( !j->state.compare_exchange_strong( expect, 1 ) ) continue;//given up by the server thread
		Json a = h( j->path, j->body, j->client );
		{
			std::lock_guard< std::mutex > l( qMx_ );
			j->answer = std::move( a );
			j->state  = 2;
		}
		qCv_.notify_all();
	}
}
}//namespace ls

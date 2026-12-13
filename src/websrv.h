// 2.3 web server for the control API (PLAN_KI_API.md section 2): HTTP on 127.0.0.1 only, bearer token,
// no CORS. The server thread never touches the show: requests wait in a queue that the UI thread runs
// (App::ApiPump -> WebServer::Pump). 2.4 adds WebSocket + LAN for the tablet remote.
//   GET  /api/v1/ping       {"ok":true,"app":"LightStage","protocol":1}
//   GET  /api/v1/commands   command list with JSON schemas (api.h ApiCommandList)
//   POST /api/v1/call       {"cmd":"show.get","args":{...}}
//   POST /api/v1/batch      {"label":"...","calls":[{"cmd":...,"args":...},...]}
#pragma once
#include "json.h"
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace ls
{
class WebServer
{
public:
	~WebServer() { Stop(); }
	//listens on 127.0.0.1:port in a background thread; wait = true: return when listening or failed (tests)
	bool Start( int port, const std::string& token, const std::string& commandsJson, std::string* err, bool wait = false );
	void Stop();
	bool Running() const { return run_; }
	bool Ready() const { return ready_; }
	bool Failed() const { return failed_; }
	int Port() const { return port_; }
	void SetToken( const std::string& t );

	//UI thread, engine lock held: answers the waiting POST requests (path, body, client) -> answer
	using Handler = std::function< Json( const std::string& path, const Json& body, const std::string& client ) >;
	void Pump( const Handler& h );
	bool Pending();

	std::atomic< uint64_t > requests{ 0 }, rejected{ 0 };
	std::string error;//set by the server thread before failed_ = true

	//request limits
	static constexpr size_t kMaxHeader = 16 * 1024;
	static constexpr size_t kMaxBody   = 1024 * 1024;
	static constexpr int kWaitMs       = 5000;//how long a request waits for the UI thread

private:
	struct Job
	{
		std::string path, client;
		Json body, answer;
		std::atomic< int > state{ 0 };//0 queued, 1 running, 2 answered, 3 given up (not run)
	};
	void Loop();
	void Serve( uintptr_t sock, uint32_t peerIp );
	Json Submit( const std::string& path, const Json& body, const std::string& client, bool& timedOut );

	std::thread th_;
	std::atomic< bool > run_{ false }, ready_{ false }, failed_{ false };
	std::atomic< uintptr_t > listen_{ ~(uintptr_t)0 };
	int port_ = 0;
	std::mutex tokMx_;
	std::string token_, commands_;
	std::mutex qMx_;
	std::condition_variable qCv_;
	std::deque< std::shared_ptr< Job > > queue_;
};
}//namespace ls

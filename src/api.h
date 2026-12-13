// 2.3 control API (PLAN_KI_API.md): a fixed list of commands that AI clients (MCP), scripts and later the
// tablet remote may call. Nothing outside this list is reachable. Every command that changes the set-up is
// one undo step. Runs on the UI thread with the engine lock held (App::ApiPump, websrv.cpp queue).
#pragma once
#include "json.h"
#include <functional>
#include <string>
#include <vector>

namespace ls
{
class App;

struct ApiCtx
{
	App& app;
	std::string client;//X-LS-Client header / "selftest" / "chat"
	std::string label; //set by a command that changes something: name of the undo step ("8 Lampen hinzugefügt")
};

struct ApiCmd
{
	std::string name;   //"show.get"
	std::string summary;//one line, English (shown to the AI as the tool description)
	Json params;        //JSON Schema of "args" (type object)
	bool changes = false;//changes the set-up: wrapped in one undo step
	bool live    = false;//changes what is on stage right now: needs "KI darf live schalten"
	bool liveIfOutput = false;//programmer values: only the visualizer while no DMX output runs, else live
	bool undoCmd = false;//undo / redo themselves: no step around them
	std::function< Json( ApiCtx&, const Json& args ) > run;
};

//thrown by commands (and argument helpers) for an orderly error answer
struct ApiError
{
	std::string code, message;
};

const std::vector< ApiCmd >& ApiCommands();
const ApiCmd* ApiFind( const std::string& name );
Json ApiCommandList();//{"protocol":1, "commands":[{name, summary, params, changes, live}]}

//one command -> {"ok":true,"result":...} or {"ok":false,"error":{"code","message"}}
Json ApiCall( App& app, const std::string& cmd, const Json& args, const std::string& client );
//several commands, one undo step; stops at the first error: {"ok", "results":[...], "done":n, "error"?}
Json ApiBatch( App& app, const Json& calls, const std::string& label, const std::string& client );
//request body of POST /api/v1/call or /api/v1/batch -> answer
Json ApiHandle( App& app, const std::string& path, const Json& body, const std::string& client );

std::string ApiNewToken();//32 hex characters, cryptographic random
}//namespace ls

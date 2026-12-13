// patch plan import: photos / screenshots of a patch list -> recognised rows -> matched lamp types -> lamps in the show.
// Recognition: Windows text recognition (offline, Windows.Media.Ocr) or Claude (online, own API key).
// Platform-neutral parts (table reconstruction, parsing, matching, channel suggestions) are in patchscan.cpp;
// the Windows OCR call is in patchscan_ocr_win.cpp.
#pragma once
#include "fixture.h"
#include "fixture_editor.h"
#include "json.h"
#include <string>
#include <vector>

namespace ls
{
//---------------------------------------------------------------- recognition input / output
struct ScanWord
{
	std::string text;
	float x0 = 0, y0 = 0, x1 = 0, y1 = 0;//pixels of the image
	int line = -1;                       //text line of the recognition (words of one line lie on one baseline)
};
struct ScanImage
{
	std::string path;
	int w = 0, h = 0;
	std::vector< uint8_t > rgba;//loaded once (preview + OCR); empty after an error
	std::string err;
};
bool ScanLoadImage( const std::string& path, ScanImage& out );//PNG / JPEG / BMP

//one lamp of the plan (as read)
struct ScanRow
{
	int id = 0;                 //lamp number of the plan, 0 = none
	std::string type, mode, name;
	int universe = 0, address = 0;//0 = unknown
	int footprint = 0;          //channels from the mode column ("8ch") or the AI, 0 = unknown
	int img = 0;                //source image
	float y = 0;                //row position in the image (pixels)
	std::vector< std::pair< int, float > > seen;//every image / row position this lamp was read at (merged readings)
	std::string addrText;       //address as read
	int quality = 0;            //fields found (merge prefers the better reading)
	std::vector< std::string > warn;
	//patch list from a file (patchfile.h): exact lamp type of the library (MVR with GDTF), place in the room (MVR)
	std::string defId;
	bool hasPos = false;
	V3 pos, rot;                //LightStage room (metres, y up) / Euler degrees
};
//channel layout of a lamp type proposed by the AI (or the offline heuristic)
struct ScanTypeHint
{
	std::string type, manufacturer, model, kind;//kind: par, bar, movinghead, strobe, blinder, hazer, dimmer, scanner, laser, effect
	int footprint = 0, pixels = 0;
	std::vector< std::string > channels, pixelChannels;//channel tokens, see ScanChannelTokens()
	float beam = 0;
	std::string note;
};
struct ScanResult
{
	std::vector< ScanRow > rows;
	std::vector< ScanTypeHint > hints;
	std::string engine;//"ocr" / "ai"
	std::string log;   //what was found (shown in the window, also the self test)
	int images = 0, rowsRead = 0, duplicates = 0, dropped = 0;
};

//table reconstruction from the words of one image; rows are appended to `res` (merged by lamp number)
void ScanParseWords( const std::vector< ScanWord >& words, int img, ScanResult& res );
//merge one reading into the list: same lamp number (or same universe/address without numbers) = same lamp
void ScanMergeRow( ScanResult& res, ScanRow&& r );
//parse helpers (also the self test)
bool ScanParseAddress( const std::string& s, int& universe, int& address );
int ScanParseFootprint( const std::string& mode );//"8ch", "8 CH", "8-Kanal", "Mode 2 (8ch)" -> 8, else 0
std::string ScanFoldDigits( const std::string& s );//OCR: O->0, l/I->1 ... inside numbers
//rows with unknown footprint: smallest address gap to the next lamp of the same universe (per type)
void ScanFillFootprints( ScanResult& res );
//rows without a number between numbered rows of the same image: the missing number (marked "Nr. ergänzt")
void ScanFillIds( ScanResult& res );

//---------------------------------------------------------------- engines
bool ScanOcrAvailable();//Windows text recognition present
//words of one image; false + err if not available / failed
bool ScanOcrImage( const ScanImage& img, std::vector< ScanWord >& words, std::string* err );
//Claude: whole plan from the images (rows + channel layouts). key / model from the settings
struct ScanAiCfg
{
	std::string key, model = "claude-sonnet-5-5";
	int timeoutSec = 120;
};
bool ScanAiImages( const std::vector< const ScanImage* >& imgs, const ScanAiCfg& cfg, ScanResult& res, std::string* err );
//Claude, text only: channel layouts for these lamp types ("type|mode|channels")
bool ScanAiLayouts( const std::vector< ScanTypeHint >& ask, const ScanAiCfg& cfg, std::vector< ScanTypeHint >& out, std::string* err );
bool ScanAiParse( const std::string& text, ScanResult& res, std::string* err );//JSON answer -> rows / hints (self test)
const std::vector< const char* >& ScanChannelTokens();
bool ScanTokenToEd( const std::string& tok, EdType& t );

//---------------------------------------------------------------- matching to the library
struct ScanCand
{
	const FixtureDef* def = nullptr;
	int mode   = -1;
	float score = 0;//0..1
};
struct ScanGroup
{
	std::string type, modeText;//as read
	int footprint = 0;
	std::vector< int > rows;      //indices into ScanResult::rows
	std::vector< ScanCand > cands;//best first
	int pick = -1;                //-1 = new lamp type (ed), else index into cands
	int mode = -1;                //chosen mode of the picked library type
	EdFixture ed;                 //proposal for a new lamp type
	std::string edSource;         //"KI" / "Vorschlag"
	bool fromHint = false;
	float Score() const { return pick >= 0 && pick < (int)cands.size() ? cands[ pick ].score : 0.0f; }
};
std::vector< ScanGroup > ScanGroupRows( const ScanResult& res, const Library& lib );
std::vector< ScanCand > ScanFindTypes( const Library& lib, const std::string& type, const std::string& modeText, int footprint, int max );
float ScanSimilarity( const std::string& a, const std::string& b );//0..1, OCR tolerant
//proposal for an unknown type: from an AI hint if there is one, else from the name and the channel count
EdFixture ScanSuggestFixture( const std::string& type, const std::string& modeText, int footprint, const ScanTypeHint* hint );
std::string ScanEdSummary( const EdFixture& f );//"Dimmer, Rot, Grün, Blau, Strobe" / "8 × (R G B)"
int ScanGuessCategory( const std::string& type );
std::string ScanProtectKey( const std::string& key );  //settings.json: DPAPI (Windows) / plain
std::string ScanUnprotectKey( const std::string& s );
int ScanCli( const std::string& images, const std::string& outPath );//--patchscan "a.png;b.png" report.txt
}//namespace ls

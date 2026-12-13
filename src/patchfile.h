// patch list from a file: MVR (My Virtual Rig: patch + places in the room + GDTF lamp types) and CSV / text tables
// of lighting consoles (columns assigned by the user, guessed from the header). Both deliver ScanRows for the
// patch plan window (patchscan.h / ui_patchscan.cpp): lamp types are matched, checked and taken over there.
#pragma once
#include "patchscan.h"

namespace ls
{
//---------------------------------------------------------------- MVR
struct MvrInfo
{
	int fixtures = 0;    //Fixture objects in the file
	int gdtfInFile = 0;  //.gdtf files in the archive
	int gdtfLoaded = 0;  //lamp types taken from them
	int gdtfFailed = 0;
	int noAddress = 0;   //lamps without a DMX address
	bool positions = false;
	std::string provider;//program that wrote the file
};
//reads the scene: one row per Fixture (number, name, type, mode, universe / address, place). GDTF files of the archive
//that the lamps use are written to `gdtfDir` (library\gdtf) and loaded into the library; rows get their defId.
bool PatchReadMvr( const std::string& path, Library& lib, const std::string& gdtfDir, ScanResult& res, MvrInfo* info, std::string* err );
//MVR matrix "{ux,uy,uz}{vx,vy,vz}{wx,wy,wz}{ox,oy,oz}" (mm, z up) -> place and Euler angles of LightStage
bool PatchMvrMatrix( const std::string& text, V3& pos, V3& rotDeg );
//groups of rows with a defId: this lamp type first and picked
void PatchApplyDefIds( const ScanResult& res, const Library& lib, std::vector< ScanGroup >& groups );

//---------------------------------------------------------------- CSV / text table
enum class CsvCol : uint8_t { Ignore, Id, Name, Maker, Type, Mode, Universe, Address, Channels, Count };
const char* PatchCsvColName( CsvCol c );//German, through Ls()
struct CsvTable
{
	std::string text;    //file as UTF-8
	std::string encoding;//"UTF-8", "UTF-16", "Windows-1252"
	char delim = ';';
	int header = -1;     //row index of the header, -1 = none
	std::vector< std::vector< std::string > > rows;
	std::vector< CsvCol > cols;
	int Columns() const { return (int)cols.size(); }
};
bool PatchReadCsv( const std::string& path, CsvTable& t, std::string* err );//reads, finds delimiter + header, guesses the columns
void PatchCsvParse( const std::string& utf8, CsvTable& t );                 //the same from text (self test)
void PatchCsvSplit( CsvTable& t );                                          //rows again with t.delim
void PatchCsvGuess( CsvTable& t );                                          //header row + columns
void PatchCsvRows( const CsvTable& t, ScanResult& res );                    //rows below the header -> lamps

//---------------------------------------------------------------- helpers
//ZIP without compression (self test, later an MVR export)
std::vector< uint8_t > PatchZipStored( const std::vector< std::pair< std::string, std::string > >& files );
int PatchFileCli( const std::string& file, const std::string& outPath );//--patchfile list.mvr report.txt
}//namespace ls

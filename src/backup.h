// backup.h - rotating backups of the open document while you work, and emergency saves when the process dies.
// Files: backupDir()/<name>_<YYYY-MM-DD_HH-MM-SS>.fchart. Kept per name: the newest S.backupKeep, plus the newest
// one of each of the S.backupHours most recent hours before those. Crash saves end in _crash and are never pruned.
#pragma once
#include <string>

void backupInit();          // fatal signal handlers; call once at startup
void backupTick();          // every loop iteration: collects a finished writer, starts a due backup
double backupDueIn();       // seconds until a backup is due, < 0 when nothing changed since the last one
void backupNow(bool wait);  // writes one from a forked child: the document as a copy-on-write snapshot
void backupMarkClean();     // the document matches a file on disk (just opened, generated, ...)
void backupOnExit();        // a last backup if something changed, then pruning
void emergencySave();       // synchronous; for a dying X connection
std::string backupDir();
std::string backupInfo();

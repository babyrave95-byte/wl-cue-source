#pragma once
// "WL Cue --convert <kvalitet> <in> <ut>": konverterar en fil i en egen process, med samma motor som WLC Batch Transcoder.
// Egen process för att en konvertering aldrig ska kunna ta processortid från visningen eller fälla programmet.
namespace convert {
// Returnerar true om programmet startades som konverterare. exit_code är då processens svar.
bool run_as_worker(int argc, char** argv, int& exit_code);
}

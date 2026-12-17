// Entry point of the "store" library. Reflection only needs the service
// declarations, so the implementations can live in any other source file.
#include "counter.hpp"
#include "kv.hpp"
#include "text.hpp"

FORGE_LIBRARY()

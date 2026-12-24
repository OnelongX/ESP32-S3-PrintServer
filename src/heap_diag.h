// Diagnostic only: attribute internal-heap pressure to a code phase.
// Enabled with -DPRINTSERVER_HEAP_DIAG=ON (tools/build-n16r8.ps1 -HeapDiag).
#pragma once
#ifdef PRINTSERVER_HEAP_DIAG
void heap_diag_note(const char *tag);
void heap_diag_stack(const char *tag, const void *sp);
#define HEAP_DIAG_NOTE(tag) heap_diag_note(tag)
#define HEAP_DIAG_STACK(tag, sp) heap_diag_stack((tag), (sp))
#else
#define HEAP_DIAG_NOTE(tag) ((void)0)
#define HEAP_DIAG_STACK(tag, sp) ((void)0)
#endif

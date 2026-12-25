// The editor: the buffer, the modes and the screen.
#ifndef UIM_EDITOR_H
#define UIM_EDITOR_H

#include "keys.h"
#include "util.h"

typedef struct Editor Editor;

/// Opens `path` (NULL for no file). `error` gets a message (to be freed) and
/// NULL is returned if the file is there but cannot be read.
Editor *editor_new(const char *path, char **error);
void editor_free(Editor *e);

void editor_handle_key(Editor *e, const Key *key);

/// Called on Ctrl-C.
void editor_interrupt(Editor *e);

/// Adds the escape sequences that draw the whole screen.
void editor_render(Editor *e, Str *out, int rows, int cols);
/// Makes the next editor_render send every row again, for when the terminal
/// may not show what was sent to it, as after it was resized.
void editor_redraw(Editor *e);

bool editor_quit(const Editor *e);

/// Where escape sequences for the terminal are added.
void editor_set_output(Editor *e, Str *out);

/// Sends a request for the shared register, which tells whether there is
/// one.
void editor_probe_shared_register(Editor *e);

/// Whether the terminal keeps a register shared by every uim running in it
/// (fm-ee2e, OSC 7520): 1, 0, or -1 until it replies or a request times out.
int editor_shared_register(const Editor *e);

/// Number of the latest request to the shared register, which
/// editor_register_timed_out is called with.
int editor_register_request(const Editor *e);

/// `p` is waiting for the shared register; keys meanwhile are queued.
bool editor_waiting_for_register(const Editor *e);

/// Called when request `request` got no reply in time.
void editor_register_timed_out(Editor *e, int request);

#endif

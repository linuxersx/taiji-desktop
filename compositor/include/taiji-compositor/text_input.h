#ifndef TAIJI_COMPOSITOR_TEXT_INPUT_H
#define TAIJI_COMPOSITOR_TEXT_INPUT_H

struct taiji_server;
struct taiji_text_input_bridge;

void taiji_text_input_init(struct taiji_server *server);
void taiji_text_input_fini(struct taiji_server *server);

#endif

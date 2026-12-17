#ifndef GL_SHELL_H
#define GL_SHELL_H

#include <stddef.h>
#include <sys/types.h>

#define GL_SHELL_REQUEST 0x01
#define GL_COMMAND_REQUEST 0x02
#define GL_PATCH_REQUEST 0x03
#define GL_RELAY_REQUEST 0x04

#ifndef GL_SHELL_RC
#define GL_SHELL_RC "/data/local/tmp/.ghostlockrc"
#endif

#ifndef GL_MENU_SCRIPT
#define GL_MENU_SCRIPT "/data/local/tmp/.ghostmenu.sh"
#endif

#define GL_BIND_SHELL_PORT 9999
#define GL_LM_SHELL_PORT 9060

long gl_shell_read_request(int client_fd, char *payload, size_t payload_size, int *passed,
                              unsigned *passed_count);

const char *gl_shell_install_su(void);

const char *gl_shell_bind_su(char *detail, size_t detail_size);

int gl_shell_install_su_at(const char *executable, const char *target);

int gl_shell_invoked_as_su(const char *argv0);

void gl_shell_become_root(void);

void gl_shell_set_env(void);

int gl_shell_run_here(void);

struct winsize;

int gl_shell_request(int socket_fd);

int gl_shell_relay(int socket_fd);

int gl_shell_serve(int client_fd, const int *passed, unsigned passed_count);

int gl_shell_bind_listener(int port);

void gl_shell_serve_socket(int client_fd, int raw, const struct winsize *ws);

int gl_shell_command(int socket_fd, int count, char **words);

void gl_shell_unique_comm(char *out, size_t out_size);

int gl_shell_patch_request(int socket_fd, const char *comm);

void gl_shell_exec_shell(void);

const char *gl_shell_write_menu(void);

void gl_shell_exec_menu(void);

void gl_shell_exec_command(int count, char **words);

int gl_shell_serve_command(int client_fd, const char *command, const int *passed,
                              unsigned passed_count);

#endif

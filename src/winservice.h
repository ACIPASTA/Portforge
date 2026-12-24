/* PortForge as a Windows service, under its own unprivileged account. */
#ifndef PF_WINSERVICE_H
#define PF_WINSERVICE_H

/* action: install, uninstall, or run (used by the service manager only). */
int pf_winservice(const char *action, const char *home);

#endif

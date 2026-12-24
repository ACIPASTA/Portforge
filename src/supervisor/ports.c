#include "supervisor/ports.h"

#include "core/json.h"

bool pf_port_free(uint16_t port)
{
    /* Both, because a program may hold only one of the two. */
    static const char *const addr[] = {"127.0.0.1", "0.0.0.0"};
    for (size_t i = 0; i < PF_COUNT(addr); i++) {
        pf_neterr e;
        pf_sock s = pf_sock_listen(addr[i], port, 1, &e);
        if (s == PF_BAD_SOCK) return false;
        pf_sock_close(s);
    }
    return true;
}

uint16_t pf_port_suggest(uint16_t port)
{
    /* Below 1024 most systems demand administrator rights. */
    uint32_t p = port < 1024 ? port + 8000u : port + 1u;
    for (int tries = 0; tries < 200 && p <= 65535; tries++, p++)
        if (pf_port_free((uint16_t)p)) return (uint16_t)p;
    return pf_port_any();
}

uint16_t pf_port_any(void)
{
    pf_sock s = pf_sock_listen("127.0.0.1", 0, 1, NULL);
    if (s == PF_BAD_SOCK) return 0;
    uint16_t p = pf_sock_local_port(s);
    pf_sock_close(s);
    return p;
}

void pf_port_report(pf_buf *out, const char *name, const char *setting, uint16_t port, bool ours)
{
    pf_port_owner o = {0};
    bool is_free = !ours && pf_port_free(port);
    if (!is_free) pf_find_port_owner(port, &o);
    pf_json_obj(out);
    pf_json_kv_str(out, "name", name);
    pf_json_kv_str(out, "setting", setting);
    pf_json_kv_int(out, "port", port);
    pf_json_kv_bool(out, "free", is_free);
    pf_json_kv_bool(out, "ours", ours);
    pf_json_kv_int(out, "ownerPid", o.pid);
    pf_json_kv_str(out, "ownerName", o.name);
    pf_json_kv_int(out, "suggestion", is_free || ours ? 0 : pf_port_suggest(port));
    pf_json_end_obj(out);
}

void pf_port_explain(uint16_t port, pf_neterr e, char *out, size_t cap)
{
    pf_port_owner o;
    if (e == PF_NET_BAD_ADDR) {
        pf_fmt(out, cap, "the address for port %u does not exist on this computer", (unsigned)port);
        return;
    }
    pf_find_port_owner(port, &o);
    if (o.found && o.pid)
        pf_fmt(out, cap, "port %u is already used by %s (process %lld)", (unsigned)port,
               o.name[0] ? o.name : "another program", (long long)o.pid);
    else if (o.found) pf_fmt(out, cap, "port %u is already used by another user's program", (unsigned)port);
    else if (e == PF_NET_DENIED)
        pf_fmt(out, cap, "the system refused port %u (it may be reserved or need administrator rights)", (unsigned)port);
    else pf_fmt(out, cap, "port %u cannot be opened", (unsigned)port);
}

/* Automatic controller backup policy: see zw_backup.h. */
#include "zw_backup.h"

#include "zw_internal.h"

uint32_t zw_backup_signature(const zw_ctrl_t *c)
{
    uint32_t h = c->info.home_id * 2654435761u + (uint32_t)c->node_count;
    for (int i = 0; i < c->node_count; i++) {
        uint32_t x = c->nodes[i]->info.id * 0x9E3779B1u;
        x ^= x >> 15;
        x *= 0x85EBCA77u;
        x ^= x >> 13;
        h += x;
    }
    return h ? h : 1;
}

/* An interview is talking to a node right now. A sleeping node waiting for its wake-up doesn't
 * count: one that never wakes up would hold backups off forever. */
static bool interview_active(const zw_ctrl_t *c)
{
    for (int i = 0; i < c->node_count; i++) {
        const zw_node_t *n = c->nodes[i];
        if (n->info.state == ZW_NODE_INTERVIEWING && (!zw_node_is_sleeping(n) || n->awake)) return true;
    }
    return false;
}

zw_backup_step_t zw_backup_tick(zw_backup_policy_t *p, zw_ctrl_t *c, uint32_t now, bool *automatic)
{
    *automatic = false;
    /* a backup just finished: save a copy */
    if (c->nvm.backups != p->seen && c->nvm.state == ZW_NVM_DONE && !c->nvm.restore && c->nvm.buf) {
        p->seen = c->nvm.backups;
        *automatic = p->auto_running;
        p->auto_running = false;
        return ZW_BACKUP_SAVE;
    }
    if (c->nvm.state != ZW_NVM_RUNNING && p->auto_running) {
        p->auto_running = false;
        return ZW_BACKUP_FAILED;
    }

    if (c->state != ZW_CTRL_READY || !c->info.home_id || c->nvm.state == ZW_NVM_RUNNING) return ZW_BACKUP_NOTHING;
    if (!p->topo_init) {
        p->topo_init = true;
        p->topo_base = c->topology_changes; /* nodes restored at startup aren't changes */
    }
    uint32_t sig = zw_backup_signature(c);
    /* excluding and re-including onto the same id leaves sig alone: count those events too */
    bool dirty = c->topology_changes != p->topo_base;
    uint32_t key = sig ^ (c->topology_changes * 0x9E3779B1u);
    if (key != p->last_key || c->incl_state != ZW_INCL_IDLE || interview_active(c) || c->heal_all) {
        p->last_key = key;
        p->stable_since = now;
        return ZW_BACKUP_NOTHING;
    }
    if (!dirty && (sig == p->saved_sig || sig == p->queued_sig)) return ZW_BACKUP_NOTHING;
    if ((uint32_t)(now - p->stable_since) < ZW_BACKUP_STABLE_MS) return ZW_BACKUP_NOTHING;
    if (p->retry_wait && (int32_t)(now - p->retry_at) < 0) return ZW_BACKUP_NOTHING;
    if (p->hold && (int32_t)(now - p->hold_until) < 0) return ZW_BACKUP_NOTHING;
    p->hold = false;
    p->retry_wait = true;
    p->retry_at = now + ZW_BACKUP_RETRY_MS;
    if (zw_ctrl_nvm_backup(c) != ZW_OK) return ZW_BACKUP_NOTHING;
    p->auto_running = true;
    return ZW_BACKUP_STARTED;
}

void zw_backup_queued(zw_backup_policy_t *p, zw_ctrl_t *c, uint32_t sig, bool automatic, bool queued)
{
    if (queued) {
        p->queued_topo_prev = p->topo_base;
        p->queued_sig = sig;
        p->topo_base = c->topology_changes;
    }
    if (automatic) zw_ctrl_nvm_free(c);
}

void zw_backup_save_result(zw_backup_policy_t *p, uint32_t sig, bool ok)
{
    if (ok) {
        p->saved_sig = sig;
        return;
    }
    if (sig && sig == p->queued_sig) {
        /* not on flash after all: this network still needs a backup (after the retry wait) */
        p->queued_sig = 0;
        p->topo_base = p->queued_topo_prev;
    }
}

void zw_backup_hold(zw_backup_policy_t *p, uint32_t now)
{
    p->hold = true;
    p->hold_until = now + ZW_BACKUP_HOLD_MS;
}

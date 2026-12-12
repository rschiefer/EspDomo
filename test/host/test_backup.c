/* Automatic controller backup policy (zw_backup.c) against the simulated stick. */
#include "harness.h"
#include "testing.h"
#include "zw_backup.h"
#include "zw_defs.h"
#include "zw_internal.h"

static harness_t H;

typedef struct {
    zw_backup_policy_t p;
    int started, saves, auto_saves, failed;
    uint32_t last_sig;
    bool fail_writes; /* the "flash" write fails */
} bk_t;

/* The platform loop: tick once a second; a SAVE is queued and written at once. */
static void bk_run(harness_t *h, bk_t *b, uint32_t ms)
{
    for (uint32_t t = 0; t < ms; t += 1000) {
        h_run(h, 1000);
        bool automatic;
        switch (zw_backup_tick(&b->p, &h->ctrl, h->now, &automatic)) {
        case ZW_BACKUP_SAVE: {
            uint32_t sig = zw_backup_signature(&h->ctrl);
            b->saves++;
            if (automatic) b->auto_saves++;
            b->last_sig = sig;
            zw_backup_queued(&b->p, &h->ctrl, sig, automatic, true);
            zw_backup_save_result(&b->p, sig, !b->fail_writes);
            break;
        }
        case ZW_BACKUP_STARTED: b->started++; break;
        case ZW_BACKUP_FAILED: b->failed++; break;
        default: break;
        }
    }
}

static void include_switch(harness_t *h)
{
    sim_node_t *s = sim_add_switch(&h->sim, 0);
    zw_ctrl_start_inclusion(&h->ctrl);
    h_run(h, 500);
    sim_press_button(&h->sim, s);
    h_run(h, 8000);
}

TEST(backup_after_device_list_change)
{
    static bk_t b;
    memset(&b, 0, sizeof(b));
    harness_t *h = &H;
    h_init(h);
    sim_add_switch(&h->sim, 2);
    CHECK(h_start_ready(h));
    b.p.saved_sig = 0;
    bk_run(h, &b, 10000);
    /* first boot with no saved backup: one is made after the stable time */
    bk_run(h, &b, ZW_BACKUP_STABLE_MS);
    bk_run(h, &b, 5000);
    CHECK_EQ(b.started, 1);
    CHECK_EQ(b.auto_saves, 1);
    CHECK(h->ctrl.nvm.buf == NULL); /* automatic: no download offer left in memory */
    CHECK_EQ(h->ctrl.nvm.state, ZW_NVM_IDLE);
    /* nothing changes: no more backups */
    bk_run(h, &b, ZW_BACKUP_RETRY_MS + 60000);
    CHECK_EQ(b.started, 1);

    /* a new device: not before the list has been stable for 5 min, then once */
    include_switch(h);
    CHECK(zw_ctrl_node(&h->ctrl, 3) != NULL);
    bk_run(h, &b, ZW_BACKUP_STABLE_MS - 20000);
    CHECK_EQ(b.started, 1);
    bk_run(h, &b, 30000);
    CHECK_EQ(b.started, 2);
    bk_run(h, &b, 5000);
    CHECK_EQ(b.auto_saves, 2);
    CHECK_EQ(b.last_sig, zw_backup_signature(&h->ctrl));
    bk_run(h, &b, ZW_BACKUP_RETRY_MS + 60000);
    CHECK_EQ(b.started, 2);

    /* a manual backup of the same list is saved but is not "automatic" and keeps its buffer */
    CHECK_EQ(zw_ctrl_nvm_backup(&h->ctrl), ZW_OK);
    bk_run(h, &b, 5000);
    CHECK_EQ(b.saves, 3);
    CHECK_EQ(b.auto_saves, 2);
    CHECK(h->ctrl.nvm.buf != NULL);
    h_deinit(h);
}

/* A copy that could not be written to flash is retried later, not forgotten. */
TEST(backup_failed_save_is_retried)
{
    static bk_t b;
    memset(&b, 0, sizeof(b));
    harness_t *h = &H;
    h_init(h);
    sim_add_switch(&h->sim, 2);
    CHECK(h_start_ready(h));
    bk_run(h, &b, 5000);
    b.p.saved_sig = zw_backup_signature(&h->ctrl); /* this network is already on flash */
    include_switch(h);
    b.fail_writes = true;
    bk_run(h, &b, ZW_BACKUP_STABLE_MS + 30000);
    CHECK_EQ(b.started, 1);
    CHECK_EQ(b.auto_saves, 1);
    b.fail_writes = false;
    bk_run(h, &b, ZW_BACKUP_RETRY_MS - 60000);
    CHECK_EQ(b.started, 1); /* waits for the retry time */
    bk_run(h, &b, 90000);
    CHECK_EQ(b.started, 2);
    CHECK_EQ(b.auto_saves, 2);
    CHECK_EQ(b.p.saved_sig, zw_backup_signature(&h->ctrl));
    bk_run(h, &b, ZW_BACKUP_RETRY_MS + 60000);
    CHECK_EQ(b.started, 2);
    h_deinit(h);
}

/* Remove a device: the id set changes, a backup follows. User activity holds it off. */
TEST(backup_after_exclusion_and_hold)
{
    static bk_t b;
    memset(&b, 0, sizeof(b));
    harness_t *h = &H;
    h_init(h);
    sim_node_t *s = sim_add_switch(&h->sim, 2);
    CHECK(h_start_ready(h));
    bk_run(h, &b, 5000);
    b.p.saved_sig = zw_backup_signature(&h->ctrl);
    zw_ctrl_start_exclusion(&h->ctrl);
    h_run(h, 500);
    sim_press_button(&h->sim, s);
    h_run(h, 3000);
    CHECK(zw_ctrl_node(&h->ctrl, 2) == NULL);
    bk_run(h, &b, ZW_BACKUP_STABLE_MS - 30000);
    zw_backup_hold(&b.p, h->now); /* the user clicked something */
    bk_run(h, &b, 60000);
    CHECK_EQ(b.started, 0);
    for (uint32_t t = 0; t < ZW_BACKUP_HOLD_MS && !b.started; t += 1000) bk_run(h, &b, 1000);
    CHECK_EQ(b.started, 1);
    /* while it runs, Add device is refused (the API says why) */
    CHECK(zw_ctrl_nvm_busy(&h->ctrl));
    CHECK_EQ(zw_ctrl_start_inclusion(&h->ctrl), ZW_ERR_INVALID);
    bk_run(h, &b, 5000);
    CHECK_EQ(b.auto_saves, 1);
    CHECK_EQ(zw_ctrl_start_inclusion(&h->ctrl), ZW_OK);
    zw_ctrl_stop_inclusion(&h->ctrl);
    h_deinit(h);
}

/* An interview in progress holds the backup (radio off would cut it short); a sleeping node
 * waiting for its wake-up does not, or a device that never wakes would block backups. */
TEST(backup_waits_for_running_interview)
{
    static bk_t b;
    memset(&b, 0, sizeof(b));
    harness_t *h = &H;
    h_init(h);
    sim_add_switch(&h->sim, 2);
    sim_add_sensor(&h->sim, 3);
    CHECK(h_start_ready(h));
    h_run(h, 5000);
    zw_node_t *n = zw_ctrl_node(&h->ctrl, 3);
    CHECK(n && n->info.state == ZW_NODE_INTERVIEWING && !n->awake);
    if (!n) return;
    bool automatic;
    uint32_t now = h->now;
    n->awake = true; /* mid-interview during its wake-up */
    int started = 0;
    for (uint32_t t = 0; t < ZW_BACKUP_STABLE_MS + 60000; t += 1000) {
        now += 1000;
        started += zw_backup_tick(&b.p, &h->ctrl, now, &automatic) == ZW_BACKUP_STARTED;
    }
    CHECK_EQ(started, 0);
    n->awake = false; /* asleep again, interview waits for the next wake-up */
    for (uint32_t t = 0; t < ZW_BACKUP_STABLE_MS + 60000 && !started; t += 1000) {
        now += 1000;
        started += zw_backup_tick(&b.p, &h->ctrl, now, &automatic) == ZW_BACKUP_STARTED;
    }
    CHECK_EQ(started, 1);
    CHECK_EQ(n->info.state, ZW_NODE_INTERVIEWING);
    h_deinit(h);
}

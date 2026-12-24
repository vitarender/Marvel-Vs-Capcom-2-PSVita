/* In-game cheats registered in the VitaRender overlay (disabled in online matches). */
#include <stdbool.h>
#include <stdint.h>

#include <vitarender.h>

#include "log.h"
#include "netplay.h"
#include "services.h"

#define SPEED_STATE_PTR 0x682f24
#define MATCH_STATE     0x68a884
#define FIGHTERS_BASE   0x683d70
#define FIGHTER_STRIDE  0x5b8
#define SHOP_OPTIONS    0x5d16b4
#define SYSTEM_STATE    0x682e94

#define S_PHASE         0x00
#define S_TIMER_SEC     0x40
#define S_TIMER_SUB     0x41
#define S_P1_GAUGE_SUB  0x56
#define S_P2_GAUGE_SUB  0x58
#define S_P1_GAUGE_LV   0x5a
#define S_P2_GAUGE_LV   0x5b
#define S_TIMER_SEC2    0x86

#define F_ONSCREEN      0x000
#define F_ASSIST_CD     0x2b4
#define F_HP            0x434
#define F_RED_HP        0x438

#define MAX_HP          144
#define MAX_GAUGE_LV    5
#define MAX_GAUGE_SUB   144
#define MAX_POINTS      9999

static bool ch_p1_inf_hp;
static bool ch_p1_max_hyper;
static bool ch_p1_no_assist_cd;
static bool ch_p2_one_hit_ko;
static bool ch_p2_empty_hyper;
static bool ch_inf_time;

/* One-shot combat actions are set on the UI thread and consumed on the PS2
 * match thread inside mvc2_cheats_tick(). */
static volatile int act_heal_p1;
static volatile int act_ko_p2;
static int installed;

static int online_active(void)
{
	return np_link_state() == NP_LINKED;
}

static void on_toggle(void *user)
{
	const char *name = (const char *)user;
	tlog("cheats: toggled %s", name ? name : "?");
}

static void on_heal_p1(void *user)
{
	(void)user;
	if (!installed || online_active())
		return;
	act_heal_p1 = 1;
	tlog("cheats: action refill P1 team health");
}

static void on_ko_p2(void *user)
{
	(void)user;
	if (!installed || online_active())
		return;
	act_ko_p2 = 1;
	tlog("cheats: action KO opponent team");
}

static void on_max_points(void *user)
{
	(void)user;
	if (!installed)
		return;
	*(volatile uint16_t *)(uintptr_t)svc_rt(SHOP_OPTIONS + 0x02) = MAX_POINTS;
	*(volatile int32_t *)(uintptr_t)svc_rt(SYSTEM_STATE + 0x48) = MAX_POINTS;
	tlog("cheats: action max Secret Factor points (%d)", MAX_POINTS);
}

static void on_reset_defaults(void *user)
{
	(void)user;
	ch_p1_inf_hp       = false;
	ch_p1_max_hyper    = false;
	ch_p1_no_assist_cd = false;
	ch_p2_one_hit_ko   = false;
	ch_p2_empty_hyper  = false;
	ch_inf_time        = false;
	act_heal_p1        = 0;
	act_ko_p2          = 0;
	tlog("cheats: reset to defaults");
}

void mvc2_cheats_install(void)
{
	if (installed)
		return;
	installed = 1;

	vrenRegisterCheatSection("Player 1");
	vrenRegisterCheatBool("Infinite Health", &ch_p1_inf_hp, on_toggle, (void *)"P1 Infinite Health");
	vrenRegisterCheatBool("Max Hyper Gauge", &ch_p1_max_hyper, on_toggle, (void *)"P1 Max Hyper Gauge");
	vrenRegisterCheatBool("Instant Assist Ready", &ch_p1_no_assist_cd, on_toggle, (void *)"P1 Instant Assist");
	vrenRegisterCheatAction("Refill Team Health", on_heal_p1, NULL);

	vrenRegisterCheatSection("Opponent (P2 / CPU)");
	vrenRegisterCheatBool("1-Hit KO", &ch_p2_one_hit_ko, on_toggle, (void *)"P2 1-Hit KO");
	vrenRegisterCheatBool("Empty Hyper Gauge", &ch_p2_empty_hyper, on_toggle, (void *)"P2 Empty Hyper Gauge");
	vrenRegisterCheatAction("KO Opponent Team", on_ko_p2, NULL);

	vrenRegisterCheatSection("Match & Extras");
	vrenRegisterCheatBool("Infinite Match Time", &ch_inf_time, on_toggle, (void *)"Infinite Match Time");
	vrenRegisterCheatAction("Max Secret Factor Points", on_max_points, NULL);

	vrenAddResetDefaultsCallback(on_reset_defaults, NULL);
	tlog("cheats: registered in VitaRender overlay");
}

/* Called once per PS2 match frame from FUN_00076e00 (mvc2.c). */
void mvc2_cheats_tick(void)
{
	if (!installed)
		return;
	if (!ch_p1_inf_hp && !ch_p1_max_hyper && !ch_p1_no_assist_cd &&
	    !ch_p2_one_hit_ko && !ch_p2_empty_hyper && !ch_inf_time &&
	    !act_heal_p1 && !act_ko_p2)
		return;
	if (!mvc2_in_match() || online_active())
		return;

	uint32_t s_addr = *(volatile uint32_t *)(uintptr_t)svc_rt(SPEED_STATE_PTR);
	if (s_addr != svc_rt(MATCH_STATE))
		return;

	volatile uint8_t *s = (volatile uint8_t *)(uintptr_t)s_addr;
	uint8_t phase = s[S_PHASE];
	/* Only touch combat state during intro/fight (1..4); leave KO/results alone */
	if (phase < 1 || phase > 4)
		return;

	uintptr_t fighters = svc_rt(FIGHTERS_BASE);

	/* Hyper Combo Gauge cheats (safe during intro & active fight) */
	if (ch_p1_max_hyper) {
		s[S_P1_GAUGE_LV] = MAX_GAUGE_LV;
		*(volatile int16_t *)(s + S_P1_GAUGE_SUB) = MAX_GAUGE_SUB;
	}
	if (ch_p2_empty_hyper) {
		s[S_P2_GAUGE_LV] = 0;
		*(volatile int16_t *)(s + S_P2_GAUGE_SUB) = 0;
	}

	/* Health, assist cooldown and timer cheats apply only while the fight is live */
	if (phase != 4)
		return;

	if (ch_p1_inf_hp || act_heal_p1) {
		act_heal_p1 = 0;
		for (int i = 0; i < 6; i += 2) {
			volatile uint8_t *f = (volatile uint8_t *)(fighters + (uintptr_t)i * FIGHTER_STRIDE);
			volatile int16_t *hp = (volatile int16_t *)(f + F_HP);
			if (*hp > 0) {
				*hp = MAX_HP;
				*(volatile int16_t *)(f + F_RED_HP) = MAX_HP;
			}
		}
	}

	if (ch_p1_no_assist_cd) {
		for (int i = 0; i < 6; i += 2) {
			volatile uint8_t *f = (volatile uint8_t *)(fighters + (uintptr_t)i * FIGHTER_STRIDE);
			if (f[F_ONSCREEN] == 0 && *(volatile int16_t *)(f + F_HP) > 0)
				*(volatile uint16_t *)(f + F_ASSIST_CD) = 0;
		}
	}

	if (act_ko_p2) {
		act_ko_p2 = 0;
		for (int i = 1; i < 6; i += 2) {
			volatile uint8_t *f = (volatile uint8_t *)(fighters + (uintptr_t)i * FIGHTER_STRIDE);
			*(volatile int16_t *)(f + F_HP) = 0;
			*(volatile int16_t *)(f + F_RED_HP) = 0;
		}
	} else if (ch_p2_one_hit_ko) {
		for (int i = 1; i < 6; i += 2) {
			volatile uint8_t *f = (volatile uint8_t *)(fighters + (uintptr_t)i * FIGHTER_STRIDE);
			volatile int16_t *hp = (volatile int16_t *)(f + F_HP);
			if (*hp > 1) {
				*hp = 1;
				*(volatile int16_t *)(f + F_RED_HP) = 1;
			}
		}
	}

	if (ch_inf_time) {
		s[S_TIMER_SEC]  = 99;
		s[S_TIMER_SEC2] = 99;
		s[S_TIMER_SUB]  = 90;
	}
}

/*
   Copyright (C) 2002-2010 Karl J. Runge <runge@karlrunge.com> 
   All rights reserved.

This file is part of x11vnc.

x11vnc is free software; you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation; either version 2 of the License, or (at
your option) any later version.

x11vnc is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with x11vnc; if not, write to the Free Software
Foundation, Inc., 675 Mass Ave, Cambridge, MA 02139, USA
or see <http://www.gnu.org/licenses/>.

In addition, as a special exception, Karl J. Runge
gives permission to link the code of its release of x11vnc with the
OpenSSL project's "OpenSSL" library (or with modified versions of it
that use the same license as the "OpenSSL" library), and distribute
the linked executables.  You must obey the GNU General Public License
in all respects for all of the code used other than "OpenSSL".  If you
modify this file, you may extend this exception to your version of the
file, but you are not obligated to do so.  If you do not wish to do
so, delete this exception statement from your version.
*/

/* -- keyboard.c -- */

#include "x11vnc.h"
#include "xwrappers.h"
#include "xrecord.h"
#include "xinerama.h"
#include "pointer.h"
#include "userinput.h"
#include "win_utils.h"
#include "rates.h"
#include "cleanup.h"
#include "allowed_input_t.h"
#include "unixpw.h"
#include "v4l.h"
#include "linuxfb.h"
#include "uinput.h"
#include "macosx.h"
#include "screen.h"
#include "xi2_devices.h"
#if !NO_X11 && HAVE_XKEYBOARD && !SKIP_XKB
/* flock() for -keymap_lock, where the system has it (LOCK_EX) */
#include <sys/file.h>
#endif


void get_keystate(int *keystate);
void clear_modifiers(int init);
int track_mod_state(rfbKeySym keysym, rfbBool down, rfbBool set);
void clear_keys(void);
void clear_locks(void);
int get_autorepeat_state(void);
int get_initial_autorepeat_state(void);
void autorepeat(int restore, int bequiet);
void check_add_keysyms(void);
int add_keysym(KeySym keysym);
void delete_added_keycodes(int bequiet);
static void delete_unpressed_added_keycodes(int bequiet);
void initialize_remap(char *infile);
int sloppy_key_check(int key, rfbBool down, rfbKeySym keysym, int *new_kc);
void switch_to_xkb_if_better(void);
char *short_kmbcf(char *str);
void initialize_allowed_input(void);
void initialize_modtweak(void);
void initialize_keyboard_and_pointer(void);
void get_allowed_input(rfbClientPtr client, allowed_input_t *input);
double typing_rate(double time_window, int *repeating);
int skip_cr_when_scaling(char *mode);
void keyboard(rfbBool down, rfbKeySym keysym, rfbClientPtr client);
void physkeys_register(rfbScreenInfoPtr screen);


static void delete_keycode(KeyCode kc, int bequiet);
static int count_added_keycodes(void);
static void add_remap(char *line);
static void add_dead_keysyms(char *str);
static void initialize_xkb_modtweak(void);
static void xkb_tweak_keyboard(rfbBool down, rfbKeySym keysym,
    rfbClientPtr client);
static void tweak_mod(signed char mod, rfbBool down, int dev_id);
static void modifier_tweak_keyboard(rfbBool down, rfbKeySym keysym,
    rfbClientPtr client);
static void pipe_keyboard(rfbBool down, rfbKeySym keysym, rfbClientPtr client);


/*
 * Routine to retreive current state keyboard.  1 means down, 0 up.
 */
void get_keystate(int *keystate) {
#if NO_X11
	RAWFB_RET_VOID
	if (!keystate) {}
	return;
#else
	int i, k;
	char keys[32];

	RAWFB_RET_VOID
	
	/* n.b. caller decides to X_LOCK or not. */
	XQueryKeymap(dpy, keys);
	for (i=0; i<32; i++) {
		char c = keys[i];

		for (k=0; k < 8; k++) {
			if (c & 0x1) {
				keystate[8*i + k] = 1;
			} else {
				keystate[8*i + k] = 0;
			}
			c = c >> 1;
		}
	}
#endif	/* NO_X11 */
}

/*
 * Try to KeyRelease any non-Lock modifiers that are down.
 */
void clear_modifiers(int init) {
#if NO_X11
	RAWFB_RET_VOID
	if (!init) {}
	return;
#else
	static KeyCode keycodes[256];
	static KeySym  keysyms[256];
	static char *keystrs[256];
	static int kcount = 0, first = 1;
	int keystate[256];
	int i, j, minkey, maxkey, syms_per_keycode;
	KeySym *keymap;
	KeySym keysym;
	KeyCode keycode;

	RAWFB_RET_VOID

	/* n.b. caller decides to X_LOCK or not. */
	if (first) {
		/*
		 * we store results in static arrays, to aid interrupted
		 * case, but modifiers could have changed during session...
		 */
		XDisplayKeycodes(dpy, &minkey, &maxkey);

		keymap = XGetKeyboardMapping(dpy, minkey, (maxkey - minkey + 1),
		    &syms_per_keycode);

		for (i = minkey; i <= maxkey; i++) {
		    for (j = 0; j < syms_per_keycode; j++) {
			char *str;
			keysym = keymap[ (i - minkey) * syms_per_keycode + j ];
			if (keysym == NoSymbol || ! ismodkey(keysym)) {
				continue;
			}
			keycode = XKeysymToKeycode(dpy, keysym);
			if (keycode == NoSymbol) {
				continue;
			}
			keycodes[kcount] = keycode;
			keysyms[kcount]  = keysym;
			str = XKeysymToString(keysym);
			if (! str) str = "null";
			keystrs[kcount]  = strdup(str);
			kcount++;
		    }
		}
		XFree_wr((void *) keymap);
		first = 0;
	}
	if (init) {
		return;
	}
	
	get_keystate(keystate);
	for (i=0; i < kcount; i++) {
		keysym  = keysyms[i];
		keycode = keycodes[i];

		if (! keystate[(int) keycode]) {
			continue;
		}

		if (clear_mods) {
			rfbLog("clear_modifiers: up: %-10s (0x%x) "
			    "keycode=0x%x\n", keystrs[i], keysym, keycode);
		}
		XTestFakeKeyEvent_wr(dpy, -1, keycode, False, CurrentTime); /* multipointer FIXME? */
	}
	XFlush_wr(dpy);
#endif	/* NO_X11 */
}

static KeySym simple_mods[] = {
	XK_Shift_L, XK_Shift_R,
	XK_Control_L, XK_Control_R,
	XK_Meta_L, XK_Meta_R,
	XK_Alt_L, XK_Alt_R,
	XK_Super_L, XK_Super_R,
	XK_Hyper_L, XK_Hyper_R,
	XK_Mode_switch,
	NoSymbol
};
#define NSIMPLE_MODS 13

int track_mod_state(rfbKeySym keysym, rfbBool down, rfbBool set) {
	KeySym sym = (KeySym) keysym;	
	static rfbBool isdown[NSIMPLE_MODS];
	static int first = 1;
	int i, cnt = 0;

	/*
	 * simple tracking method for the modifier state without
	 * contacting the Xserver.  Ignores, of course what keys are
	 * pressed on the physical display.
	 *
	 * This is unrelated to our mod_tweak and xkb stuff.
	 * Just a simple thing for wireframe/scroll heuristics, 
	 * sloppy keys etc.
	 */

	if (first) {
		for (i=0; i<NSIMPLE_MODS; i++) {
			isdown[i] = FALSE;
		}
		first = 0;
	}

	if (sym != NoSymbol) {
		for (i=0; i<NSIMPLE_MODS; i++) {
			if (sym == simple_mods[i]) {
				if (set) {
					isdown[i] = down;
					return 1;
				} else {
					if (isdown[i]) {
						return 1;
					} else {
						return 0;
					}
				}
				break;
			}
		}
		/* not a modifier */
		if (set) {
			return 0;
		} else {
			return -1;
		}
	}

	/* called with NoSymbol: return number currently pressed: */
	for (i=0; i<NSIMPLE_MODS; i++) {
		if (isdown[i]) {
			cnt++;
		}
	}
	return cnt;
}

/*
 * Attempt to set all keys to Up position.  Can mess up typing at the
 * physical keyboard so use with caution.
 */
void clear_keys(void) {
	int k, keystate[256];

	RAWFB_RET_VOID
	
	/* n.b. caller decides to X_LOCK or not. */
	get_keystate(keystate);
	for (k=0; k<256; k++) {
		if (keystate[k]) {
			KeyCode keycode = (KeyCode) k;
			rfbLog("clear_keys: keycode=%d\n", keycode);
			XTestFakeKeyEvent_wr(dpy, -1, keycode, False, CurrentTime);/* multipointer FIXME? */
		}
	}
	XFlush_wr(dpy);
}
		

void clear_locks(void) {
#if NO_X11
	RAWFB_RET_VOID
	return;
#else
	XModifierKeymap *map;
	int i, j, k = 0;
	unsigned int state = 0;

	RAWFB_RET_VOID

	/* n.b. caller decides to X_LOCK or not. */
#if HAVE_XKEYBOARD
	if (xkb_present) {
		XkbStateRec kbstate;
		XkbGetState(dpy, XkbUseCoreKbd, &kbstate);
		rfbLog("locked:  0x%x\n", kbstate.locked_mods);
		rfbLog("latched: 0x%x\n", kbstate.latched_mods);
		rfbLog("compat:  0x%x\n", kbstate.compat_state);
		state = kbstate.locked_mods;
		if (! state) {
			state = kbstate.compat_state;
		}
	} else 
#endif
	{
		state = mask_state();
		/* this may contain non-locks too... */
		rfbLog("state:   0x%x\n", state);
	}
	if (! state) {
		return;
	}
	map = XGetModifierMapping(dpy);
	if (! map) {
		return;
	}
	for (i = 0; i < 8; i++) {
		int did = 0;
		for (j = 0; j < map->max_keypermod; j++) {
			if (! did && state & (0x1 << i)) {
				if (map->modifiermap[k]) {
					KeyCode key = map->modifiermap[k];
					KeySym ks = XKeycodeToKeysym_wr(dpy, key, 0);
					char *nm = XKeysymToString(ks);
					rfbLog("toggling: %03d / %03d -- %s\n", key, ks, nm ? nm : "BadKey");
					did = 1;
					XTestFakeKeyEvent_wr(dpy, -1, key, True, CurrentTime); /* multipointer FIXME? */
					usleep(10*1000);
					XTestFakeKeyEvent_wr(dpy, -1, key, False, CurrentTime);
					XFlush_wr(dpy);
				}
			}
			k++;
		}
	}
	XFreeModifiermap(map);
	XFlush_wr(dpy);
	rfbLog("state:   0x%x\n", mask_state());
#endif
}

/*
 * Kludge for -norepeat option: we turn off keystroke autorepeat in
 * the X server when clients are connected.  This may annoy people at
 * the physical display.  We do this because 'key down' and 'key up'
 * user input events may be separated by 100s of ms due to screen fb
 * processing or link latency, thereby inducing the X server to apply
 * autorepeat when it should not.  Since the *client* is likely doing
 * keystroke autorepeating as well, it kind of makes sense to shut it
 * off if no one is at the physical display...
 */
static int save_auto_repeat = -1;

int get_autorepeat_state(void) {
#if NO_X11
	RAWFB_RET(0)
	return 0;
#else
	XKeyboardState kstate;

	RAWFB_RET(0)

	X_LOCK;
	XGetKeyboardControl(dpy, &kstate);
	X_UNLOCK;
	return kstate.global_auto_repeat;
#endif	/* NO_X11 */
}

int get_initial_autorepeat_state(void) {
	if (save_auto_repeat < 0) {
		save_auto_repeat = get_autorepeat_state();
	}
	return save_auto_repeat;
}

void autorepeat(int restore, int bequiet) {
#if NO_X11
	RAWFB_RET_VOID
	if (!restore || !bequiet) {}
	return;
#else
	int global_auto_repeat;
	XKeyboardControl kctrl;

	RAWFB_RET_VOID

	if (restore) {
		if (save_auto_repeat < 0) {
			return;		/* nothing to restore */
		}
		global_auto_repeat = get_autorepeat_state();
		/* read state and skip restore if equal (e.g. no clients) */
		if (global_auto_repeat == save_auto_repeat) {
			return;
		}

		X_LOCK;
		kctrl.auto_repeat_mode = save_auto_repeat;
		XChangeKeyboardControl(dpy, KBAutoRepeatMode, &kctrl);
		XFlush_wr(dpy);
		X_UNLOCK;

		if (! bequiet && ! quiet) {
			rfbLog("Restored X server key autorepeat to: %d\n",
			    save_auto_repeat);
		}
	} else {
		global_auto_repeat = get_autorepeat_state();
		if (save_auto_repeat < 0) {
			/*
			 * we only remember the state at startup
			 * to avoid confusing ourselves later on.
			 */
			save_auto_repeat = global_auto_repeat;
		}

		X_LOCK;
		kctrl.auto_repeat_mode = AutoRepeatModeOff;
		XChangeKeyboardControl(dpy, KBAutoRepeatMode, &kctrl);
		XFlush_wr(dpy);
		X_UNLOCK;

		if (! bequiet && ! quiet) {
			rfbLog("Disabled X server key autorepeat.\n");
			if (no_repeat_countdown >= 0) {
				rfbLog("  to force back on run: 'xset r on' (%d "
				    "times)\n", no_repeat_countdown+1);
			}
		}
	}
#endif	/* NO_X11 */
}

/*
 * We periodically delete any keysyms we have added, this is to
 * lessen our effect on the X server state if we are terminated abruptly
 * and cannot clear them and also to clear out any strange little used
 * ones that would just fill up the keymapping. 
 */
void check_add_keysyms(void) {
	static time_t last_check = 0;
	int clear_freq = 300, quiet = 1, count; 
	time_t now = time(NULL);

	if (unixpw_in_progress) return;

	if (now > last_check + clear_freq) {
		count = count_added_keycodes();
		/*
		 * only really delete if they have not typed recently
		 * and we have added 8 or more.
		 */
		if (now > last_keyboard_input + 5 && count >= 8) {
			X_LOCK;
			delete_unpressed_added_keycodes(quiet);
			X_UNLOCK;
		}
		last_check = now;
	}
}

static KeySym added_keysyms[0x100];
#if !NO_X11
/* when each added keycode was last used, so the oldest can be reused */
static unsigned long added_last_use[0x100];
static unsigned long added_use_clock = 0;
#endif
/* a keycode was just given a keysym, see keymap_settle() */
static int keymap_settle_pending = 0;

/* these are just for rfbLog messages: */
static KeySym alltime_added_keysyms[1024];
static int alltime_len = 1024;
static int alltime_num = 0;

#if !NO_X11
static int keysyms_include(KeySym *syms, int nsyms, KeySym keysym) {
	int i;

	for (i=0; i < nsyms; i++) {
		if (syms[i] == keysym) {
			return 1;
		}
	}
	return 0;
}

/* whether keycode kc produces keysym now, since other clients may remap it */
static int keycode_holds_keysym(int kc, KeySym keysym) {
	int syms_per_keycode, holds;
	KeySym *syms = XGetKeyboardMapping(dpy, kc, 1, &syms_per_keycode);

	if (syms == NULL) {
		return 0;
	}
	holds = keysyms_include(syms, syms_per_keycode, keysym);
	XFree_wr(syms);
	return holds;
}
#endif	/* !NO_X11 */

/*
 * The keycode lookup tables are only rebuilt after MappingNotify, so they
 * can still show a keysym on a keycode we have since given another one.
 * When they name a keycode we added for a keysym other than the one we
 * gave it, ask the X server: if the keycode really produces that keysym,
 * another client has remapped it and it is no longer ours; if not, the
 * match is stale.  Call with the X lock held.
 */
static int added_keycode_stale(int kc, KeySym keysym) {
#if NO_X11
	if (!kc || !keysym) {}
	return 0;
#else
	if (kc <= 0 || kc >= 0x100 || added_keysyms[kc] == NoSymbol) {
		return 0;
	}
	if (added_keysyms[kc] == keysym) {
		added_last_use[kc] = ++added_use_clock;
		return 0;
	}
	if (keycode_holds_keysym(kc, keysym)) {
		/* a pressed one stays ours until its release has found it */
		if (! keycode_state[kc]) {
			added_keysyms[kc] = NoSymbol;
		}
		return 0;
	}
	return 1;
#endif
}

/*
 * The keycode we added for keysym, or 0.  A pressed keycode is returned
 * even if another client remapped it, so its release goes to the key that
 * went down.  This is all a key release uses: a release never maps a
 * keycode.  Call with the X lock held.
 */
static int added_keycode_for(KeySym keysym) {
#if NO_X11
	if (!keysym) {}
	return 0;
#else
	int n;

	if (keysym == NoSymbol) {
		return 0;
	}
	/* there can be a race before MappingNotify */
	for (n=0; n < 0x100; n++) {
		if (added_keysyms[n] != keysym) {
			continue;
		}
		if (keycode_state[n] || keycode_holds_keysym(n, keysym)) {
			added_last_use[n] = ++added_use_clock;
			return n;
		}
		/* another client remapped it, so it is no longer ours */
		added_keysyms[n] = NoSymbol;
	}
	return 0;
#endif
}

#if !NO_X11
/* milliseconds to wait after mapping a keysym, X11VNC_KEYMAP_SETTLE_MS */
static int keymap_settle_ms(void) {
	static int ms = -1;

	if (ms < 0) {
		char *env = getenv("X11VNC_KEYMAP_SETTLE_MS");

		ms = env ? atoi(env) : 0;
		if (ms < 0) {
			ms = 0;
		} else if (ms > 100) {
			ms = 100;
		}
	}
	return ms;
}
#endif	/* !NO_X11 */

/*
 * Give clients a moment to read a mapping we just made before the key
 * arrives.  Some keep a second copy of the keymap on another X connection
 * (GTK in Chromium) and would otherwise read the key with the keysym it
 * had before.  Call with the X lock held; it is kept while waiting.
 */
static void keymap_settle(void) {
#if NO_X11
	keymap_settle_pending = 0;
	return;
#else
	int ms;

	if (! keymap_settle_pending) {
		return;
	}
	keymap_settle_pending = 0;
	ms = keymap_settle_ms();
	if (ms <= 0) {
		return;
	}
	XSync(dpy, False);
	usleep(ms * 1000);
#endif
}

#if !NO_X11
static void map_added_keysym(int kc, KeySym keysym, int syms_per_keycode,
    int reused) {
	static int reuse_msg = 0;
	int i, j, didmsg = 0;
	char *str;
	KeySym newks[8];

	for (i=0; i<8; i++) {
		newks[i] = NoSymbol;
	}
	if (add_keysyms == 2) {
		newks[0] = keysym;	/* XXX remove me */
	} else {
		for(i=0; i < syms_per_keycode; i++) {
			newks[i] = keysym;
			if (i >= 7) break;
		}
	}

	XChangeKeyboardMapping(dpy, kc, syms_per_keycode, newks, 1);

	if (alltime_num >= alltime_len) {
		didmsg = 1;	/* something weird */
	} else {
		for (j=0; j<alltime_num; j++) {
			if (alltime_added_keysyms[j] == keysym) {
				didmsg = 1;
				break;
			}
		}
	}
	if (! didmsg && ! reused) {
		str = XKeysymToString(keysym);
		rfbLog("added missing keysym to X display: %03d "
		    "0x%x \"%s\"\n", kc, keysym, str ? str : "null");

		if (alltime_num < alltime_len) {
			alltime_added_keysyms[alltime_num++] = keysym;
		}
	}
	/* once only: logging every reuse would record what is typed */
	if (reused && (! reuse_msg || debug_keyboard)) {
		rfbLog("no empty keycodes left, reusing added keycode %03d\n",
		    kc);
		reuse_msg = 1;
	}

	XFlush_wr(dpy);
	added_keysyms[kc] = keysym;
	added_last_use[kc] = ++added_use_clock;
	keymap_settle_pending = 1;
}
#endif	/* !NO_X11 */

int add_keysym(KeySym keysym) {
	static int first = 1;
	int n;
#if NO_X11
	if (first) {
		for (n=0; n < 0x100; n++) {
			added_keysyms[n] = NoSymbol;
		}
		first = 0;
	}
	RAWFB_RET(0)
	if (!keysym) {}
	return 0;
#else
	int minkey, maxkey, syms_per_keycode;
	int kc, ret = 0;
	KeySym *keymap;

	if (first) {
		for (n=0; n < 0x100; n++) {
			added_keysyms[n] = NoSymbol;
		}
		first = 0;
	}

	RAWFB_RET(0)

	if (keysym == NoSymbol) {
		return 0;
	}
	ret = added_keycode_for(keysym);
	if (ret) {
		return ret;
	}

	XDisplayKeycodes(dpy, &minkey, &maxkey);
	keymap = XGetKeyboardMapping(dpy, minkey, (maxkey - minkey + 1),
	    &syms_per_keycode);

	for (kc = minkey+1; kc <= maxkey; kc++) {
		int is_empty = 1;

		for (n=0; n < syms_per_keycode; n++) {
			if (keymap[ (kc-minkey) * syms_per_keycode + n]
			    != NoSymbol) {
				is_empty = 0;
				break;
			}
		}
		if (! is_empty) {
			continue;
		}

		map_added_keysym(kc, keysym, syms_per_keycode, 0);
		ret = kc;
		break;
	}

	/*
	 * No empty keycode is left.  Rather than drop the keystroke, reuse
	 * the keycode we added that was used longest ago.  One that is still
	 * pressed is never taken, and one that another client has remapped
	 * since is no longer ours.
	 */
	if (! ret) {
		int oldest = 0;

		for (kc = minkey+1; kc <= maxkey && kc < 0x100; kc++) {
			if (added_keysyms[kc] == NoSymbol || keycode_state[kc]) {
				continue;
			}
			if (! keysyms_include(
			    &keymap[ (kc-minkey) * syms_per_keycode ],
			    syms_per_keycode, added_keysyms[kc])) {
				added_keysyms[kc] = NoSymbol;
				continue;
			}
			if (! oldest ||
			    added_last_use[kc] < added_last_use[oldest]) {
				oldest = kc;
			}
		}
		if (oldest) {
			map_added_keysym(oldest, keysym, syms_per_keycode, 1);
			ret = oldest;
		}
	}
	XFree_wr(keymap);
	return ret;
#endif	/* NO_X11 */
}

static void delete_keycode(KeyCode kc, int bequiet) {
#if NO_X11
	RAWFB_RET_VOID
	if (!kc || !bequiet) {}
	return;
#else
	int minkey, maxkey, syms_per_keycode, i;
	KeySym *keymap;
	KeySym ksym, newks[8];
	char *str;

	RAWFB_RET_VOID

	XDisplayKeycodes(dpy, &minkey, &maxkey);
	keymap = XGetKeyboardMapping(dpy, minkey, (maxkey - minkey + 1),
	    &syms_per_keycode);

	for (i=0; i<8; i++) {
		newks[i] = NoSymbol;
	}

	XChangeKeyboardMapping(dpy, kc, syms_per_keycode, newks, 1);

	if (! bequiet && ! quiet) {
		ksym = XKeycodeToKeysym_wr(dpy, kc, 0);
		str = XKeysymToString(ksym);
		rfbLog("deleted keycode from X display: %03d 0x%x \"%s\"\n",
		    kc, ksym, str ? str : "null");
	}

	XFree_wr(keymap);
	XFlush_wr(dpy);
#endif	/* NO_X11 */
}

static int count_added_keycodes(void) {
	int kc, count = 0;
	for (kc = 0; kc < 0x100; kc++) {
		if (added_keysyms[kc] != NoSymbol) {
			count++;
		}
	}
	return count;
}

void delete_added_keycodes(int bequiet) {
	int kc;
	for (kc = 0; kc < 0x100; kc++) {
		if (added_keysyms[kc] != NoSymbol) {
			delete_keycode(kc, bequiet);
			added_keysyms[kc] = NoSymbol;
		}
	}
}

/* the periodic clearing keeps pressed keys, so their release finds them */
static void delete_unpressed_added_keycodes(int bequiet) {
	int kc;
	for (kc = 0; kc < 0x100; kc++) {
		if (added_keysyms[kc] != NoSymbol && ! keycode_state[kc]) {
			delete_keycode(kc, bequiet);
			added_keysyms[kc] = NoSymbol;
		}
	}
}

/*
 * The following is for an experimental -remap option to allow the user
 * to remap keystrokes.  It is currently confusing wrt modifiers...
 */
typedef struct keyremap {
	KeySym before;
	KeySym after;
	int isbutton;
	struct keyremap *next;
} keyremap_t;

static keyremap_t *keyremaps = NULL;

static void add_remap(char *line) {
	char str1[256], str2[256];
	KeySym ksym1, ksym2;
	int isbtn = 0;
	unsigned int i;
	static keyremap_t *current = NULL;
	keyremap_t *remap;

	if (sscanf(line, "%s %s", str1, str2) != 2) {
		rfbLogEnable(1);
		rfbLog("remap: invalid line: %s\n", line);
		clean_up_exit(1);
	}
	if (sscanf(str1, "0x%x", &i) == 1) {
		ksym1 = (KeySym) i;
	} else {
		ksym1 = XStringToKeysym(str1);
	}
	if (sscanf(str2, "0x%x", &i) == 1) {
		ksym2 = (KeySym) i;
	} else {
		ksym2 = XStringToKeysym(str2);
	}
	if (ksym2 == NoSymbol) {
		if (sscanf(str2, "Button%u", &i) == 1) {
			ksym2 = (KeySym) i;
			isbtn = 1; 
		}
	}
	if (ksym1 == NoSymbol || ksym2 == NoSymbol) {
		if (strcasecmp(str2, "NoSymbol") && strcasecmp(str2, "None")) {
			rfbLog("warning: skipping invalid remap line: %s", line);
			return;
		}
	}
	remap = (keyremap_t *) malloc((size_t) sizeof(keyremap_t));
	remap->before = ksym1;
	remap->after  = ksym2;
	remap->isbutton = isbtn;
	remap->next   = NULL;

	rfbLog("remapping: (%s, 0x%x) -> (%s, 0x%x) isbtn=%d\n", str1,
	    ksym1, str2, ksym2, isbtn);

	if (keyremaps == NULL) {
		keyremaps = remap;
	} else {
		current->next = remap;
	}
	current = remap;
}

static void add_dead_keysyms(char *str) {
	char *p, *q;
	int i;
	char *list[] = {
		"g grave dead_grave",
		"a acute dead_acute",
		"c asciicircum dead_circumflex",
		"t asciitilde dead_tilde",
		"m macron dead_macron",
		"b breve dead_breve",
		"D abovedot dead_abovedot",
		"d diaeresis dead_diaeresis",
		"o degree dead_abovering",
		"A doubleacute dead_doubleacute",
		"r caron dead_caron",
		"e cedilla dead_cedilla",
/*		"x XXX-ogonek dead_ogonek", */
/*		"x XXX-belowdot dead_belowdot", */
/*		"x XXX-hook dead_hook", */
/*		"x XXX-horn dead_horn", */
		NULL
	};

	p = str;

	while (*p != '\0') {
		if (isspace((unsigned char) (*p))) {
			*p = '\0';
		}
		p++;
	}

	if (!strcmp(str, "DEAD")) {
		for (i = 0; list[i] != NULL; i++) {
			p = list[i] + 2;
			add_remap(p);
		}
	} else if (!strcmp(str, "DEAD=missing")) {
		for (i = 0; list[i] != NULL; i++) {
			KeySym ksym, ksym2;
			int inmap = 0;

			p = strdup(list[i] + 2);
			q = strchr(p, ' ');
			if (q == NULL) {
				free(p);
				continue;
			}
			*q = '\0';
			ksym = XStringToKeysym(p);
			*q = ' ';
			if (ksym == NoSymbol) {
				free(p);
				continue;
			}
			if (XKeysymToKeycode(dpy, ksym)) {
				inmap = 1;
			}
#if HAVE_XKEYBOARD
			if (! inmap && xkb_present && dpy) {
				int kc, grp, lvl;
				for (kc = 0; kc < 0x100; kc++) {
				    for (grp = 0; grp < 4; grp++) {
					for (lvl = 0; lvl < 8; lvl++) {
						ksym2 = XkbKeycodeToKeysym(dpy,
						    kc, grp, lvl);
						if (ksym2 == NoSymbol) {
							continue;
						}
						if (ksym2 == ksym) {
							inmap = 1;
							break;
						}
					}
				    }
				}
			}
#else
			if ((ksym2 = 0)) {}
#endif
			if (! inmap) {
				add_remap(p);
			}
			free(p);
		}
	} else if ((p = strchr(str, '=')) != NULL) {
		while (*p != '\0') {
			for (i = 0; list[i] != NULL; i++) {
				q = list[i];
				if (*p == *q) {
					q += 2;
					add_remap(q);
					break;
				}
			}
			p++;
		}
	}
}

/*
 * process the -remap string (file or mapping string)
 */
void initialize_remap(char *infile) {
	FILE *in;
	char *p, *q, line[256];

	if (keyremaps != NULL) {
		/* free last remapping */
		keyremap_t *next_remap, *curr_remap = keyremaps;
		while (curr_remap != NULL) {
			next_remap = curr_remap->next;
			free(curr_remap);
			curr_remap = next_remap;
		}
		keyremaps = NULL;
	}
	if (infile == NULL || *infile == '\0') {
		/* just unset remapping */
		return;
	}

	in = fopen(infile, "r"); 
	if (in == NULL) {
		/* assume cmd line key1-key2,key3-key4 */
		if (strstr(infile, "DEAD") == infile) {
			;
		} else if (!strchr(infile, '-')) {
			rfbLogEnable(1);
			rfbLog("remap: cannot open: %s\n", infile);
			rfbLogPerror("fopen");
			clean_up_exit(1);
		}
		if ((in = tmpfile()) == NULL) {
			rfbLogEnable(1);
			rfbLog("remap: cannot open tmpfile for %s\n", infile);
			rfbLogPerror("tmpfile");
			clean_up_exit(1);
		}

		/* copy in the string to file format */
		p = infile;
		while (*p) {
			if (*p == '-') {
				fprintf(in, " ");
			} else if (*p == ',' || *p == ' ' ||  *p == '\t') {
				fprintf(in, "\n");
			} else {
				fprintf(in, "%c", *p);
			}
			p++;
		}
		fprintf(in, "\n");
		fflush(in);	
		rewind(in);
	}

	while (fgets(line, sizeof line, in) != NULL) {
		p = lblanks(line);
		if (*p == '\0') {
			continue;
		}
		if (strchr(line, '#')) {
			continue;
		}

		if (strstr(p, "DEAD") == p)  {
			add_dead_keysyms(p);
			continue;
		}
		if ((q = strchr(line, '-')) != NULL) {
			/* allow Keysym1-Keysym2 notation */
			*q = ' ';	
		}
		add_remap(p);
	}
	fclose(in);
}

/*
 * preliminary support for using the Xkb (XKEYBOARD) extension for handling
 * user input.  inelegant, slow, and incomplete currently... but initial
 * tests show it is useful for some setups.
 */
typedef struct keychar {
	KeyCode code;
	int group;
	int level;
} keychar_t;

/* max number of key groups and shift levels we consider */
#define GRP 4
#define LVL 8
static int lvl_max, grp_max, kc_min, kc_max;
static KeySym xkbkeysyms[0x100][GRP][LVL];
static unsigned int xkbstate[0x100][GRP][LVL];
static unsigned int xkbignore[0x100][GRP][LVL];
static unsigned int xkbmodifiers[0x100][GRP][LVL];
static int multi_key[0x100], mode_switch[0x100], skipkeycode[0x100];
static int shift_keys[0x100];

/*
 * for trying to order the keycodes to avoid problems, note the
 * *first* keycode bound to it.  kc_vec will be a permutation
 * of 1...256 to get them in the preferred order.
 */
static int kc_vec[0x100];
static int kc1_shift, kc1_control, kc1_caplock, kc1_alt;
static int kc1_meta, kc1_numlock, kc1_super, kc1_hyper;
static int kc1_mode_switch, kc1_iso_level3_shift, kc1_multi_key;
	
int sloppy_key_check(int key, rfbBool down, rfbKeySym keysym, int *new_kc) {
	if (!sloppy_keys) {
		return 0;
	}

	RAWFB_RET(0)
#if NO_X11
	if (!key || !down || !keysym || !new_kc) {}
	return 0;
#else
	
	if (!down && !keycode_state[key] && !IsModifierKey(keysym)) {
		int i, cnt = 0, downkey = -1;
		int nmods_down = track_mod_state(NoSymbol, FALSE, FALSE);
		int mods_down[256];

		if (nmods_down) {
			/* tracking to skip down modifier keycodes. */
			for(i=0; i<256; i++) {
				mods_down[i] = 0;
			}
			i = 0;
			while (simple_mods[i] != NoSymbol) {
				KeySym ksym = simple_mods[i];
				KeyCode k = XKeysymToKeycode(dpy, ksym);
				if (k != NoSymbol && keycode_state[(int) k]) {
					mods_down[(int) k] = 1;
				}
				
				i++;
			}
		}
		/*
		 * the keycode is already up... look for a single one
		 * (non modifier) that is down
		 */
		for (i=0; i<256; i++) {
			if (keycode_state[i]) {
				if (nmods_down && mods_down[i]) {
					continue;
				}
				cnt++;
				downkey = i;
			}
		}
		if (cnt == 1) {
			if (debug_keyboard) {
				fprintf(stderr, "    sloppy_keys: %d/0x%x "
				    "-> %d/0x%x  (nmods: %d)\n", (int) key,
				    (int) key, downkey, downkey, nmods_down);
			}
			*new_kc = downkey;
			return 1;
		}
	}
	return 0;
#endif	/* NO_X11 */
}

#if !HAVE_XKEYBOARD || SKIP_XKB

/* empty functions for no xkb */
static void initialize_xkb_modtweak(void) {}
static void xkb_tweak_keyboard(rfbBool down, rfbKeySym keysym,
    rfbClientPtr client) {
	if (!client || !down || !keysym) {} /* unused vars warning: */
}
void switch_to_xkb_if_better(void) {}

#else

/*
 * Keys whose second group x11vnc filled with one character for a physical
 * key press (-physical_keys always), and that character.  See
 * physkeys_fill().
 */
static unsigned char physkeys_filled[256];
static KeySym physkeys_fill_sym[256];
/* during a refill, the character it replaces, which a crash may leave */
static KeySym physkeys_fill_old[256];
static void physkeys_xtest(int dev_id, KeyCode kc, Bool down);

void switch_to_xkb_if_better(void) {
	KeySym keysym, *keymap;
	int miss_noxkb[256], miss_xkb[256], missing_noxkb = 0, missing_xkb = 0;
	int i, j, k, n, minkey, maxkey, syms_per_keycode;
	int syms_gt_4 = 0;
	int kc, grp, lvl;

	/* non-alphanumeric on us keyboard */
	KeySym must_have[] = {
		XK_exclam,
		XK_at,
		XK_numbersign,
		XK_dollar,
		XK_percent,
/*		XK_asciicircum, */
		XK_ampersand,
		XK_asterisk,
		XK_parenleft,
		XK_parenright,
		XK_underscore,
		XK_plus,
		XK_minus,
		XK_equal,
		XK_bracketleft,
		XK_bracketright,
		XK_braceleft,
		XK_braceright,
		XK_bar,
		XK_backslash,
		XK_semicolon,
/*		XK_apostrophe, */
		XK_colon,
		XK_quotedbl,
		XK_comma,
		XK_period,
		XK_less,
		XK_greater,
		XK_slash,
		XK_question,
/*		XK_asciitilde, */
/*		XK_grave, */
		NoSymbol
	};

	if (! use_modifier_tweak || got_noxkb) {
		return;
	}
	if (use_xkb_modtweak) {
		/* already using it */
		return;
	}
	RAWFB_RET_VOID

	XDisplayKeycodes(dpy, &minkey, &maxkey);

	keymap = XGetKeyboardMapping(dpy, minkey, (maxkey - minkey + 1),
	    &syms_per_keycode);

	/* handle alphabetic char with only one keysym (no upper + lower) */
	for (i = minkey; i <= maxkey; i++) {
		KeySym lower, upper;
		/* 2nd one */
		keysym = keymap[(i - minkey) * syms_per_keycode + 1];
		if (keysym != NoSymbol) {
			continue;
		}
		/* 1st one */
		keysym = keymap[(i - minkey) * syms_per_keycode + 0];
		if (keysym == NoSymbol) {
			continue;
		}
		XConvertCase(keysym, &lower, &upper);
		if (lower != upper) {
			keymap[(i - minkey) * syms_per_keycode + 0] = lower;
			keymap[(i - minkey) * syms_per_keycode + 1] = upper;
		}
	}

	k = 0;
	while (must_have[k] != NoSymbol) {
		int gotit = 0;
		KeySym must = must_have[k];
		for (i = minkey; i <= maxkey; i++) {
		    for (j = 0; j < syms_per_keycode; j++) {
			keysym = keymap[(i-minkey) * syms_per_keycode + j];
			if (j >= 4) {
			    if (k == 0 && keysym != NoSymbol) {
				/* for k=0 count the high keysyms */
				syms_gt_4++;
				if (debug_keyboard > 1) {
					char *str = XKeysymToString(keysym);
					fprintf(stderr, "- high keysym mapping"
					    ": at %3d j=%d "
					    "'%s'\n", i, j, str ? str : "null");
				}
			    }
			    continue;
			}
			if (keysym == must) {
				if (debug_keyboard > 1) {
					char *str = XKeysymToString(must);
					fprintf(stderr, "- at %3d j=%d found "
					    "'%s'\n", i, j, str ? str : "null");
				}
				/* n.b. do not break, see syms_gt_4 above. */
				gotit = 1;
			}
		    }
		}
		if (! gotit) {
			if (debug_keyboard > 1) {
				char *str = XKeysymToString(must);
				KeyCode kc = XKeysymToKeycode(dpy, must);
				fprintf(stderr, "- did not find 0x%lx '%s'\t"
				    "Ks2Kc: %d\n", must, str ? str:"null", kc); 
				if (kc != None) {
					int j2;
					for(j2=0; j2<syms_per_keycode; j2++) {
						keysym = keymap[(kc-minkey) *
						    syms_per_keycode + j2];
						fprintf(stderr, "  %d=0x%lx",
						    j2, keysym);
					}
					fprintf(stderr, "\n");
				}
			}
			missing_noxkb++;
			miss_noxkb[k] = 1;
		} else {
			miss_noxkb[k] = 0;
		}
		k++;
	}
	n = k;

	XFree_wr(keymap);
	if (missing_noxkb == 0 && syms_per_keycode > 4 && syms_gt_4 >= 0) {
		/* we used to have syms_gt_4 >= 8, now always on. */
		if (! raw_fb_str) {
			rfbLog("\n");
			rfbLog("XKEYBOARD: number of keysyms per keycode %d is greater\n", syms_per_keycode);
			rfbLog("  than 4 and %d keysyms are mapped above 4.\n", syms_gt_4);
			rfbLog("  Automatically switching to -xkb mode.\n");
			rfbLog("  If this makes the key mapping worse you can\n");
			rfbLog("  disable it with the \"-noxkb\" option.\n");
			rfbLog("  Also, remember \"-remap DEAD\" for accenting characters.\n");
			rfbLog("\n");
		}

		use_xkb_modtweak = 1;
		return;

	} else if (missing_noxkb == 0) {
		if (! raw_fb_str) {
			rfbLog("\n");
			rfbLog("XKEYBOARD: all %d \"must have\" keysyms accounted for.\n", n);
			rfbLog("  Not automatically switching to -xkb mode.\n");
			rfbLog("  If some keys still cannot be typed, try using -xkb.\n");
			rfbLog("  Also, remember \"-remap DEAD\" for accenting characters.\n");
			rfbLog("\n");
		}
		return;
	}

	for (k=0; k<n; k++) {
		miss_xkb[k] = 1;
	}

	for (kc = 0; kc < 0x100; kc++) {
	    for (grp = 0; grp < GRP; grp++) {
		for (lvl = 0; lvl < LVL; lvl++) {
			/* look up the Keysym, if any */
			keysym = XkbKeycodeToKeysym(dpy, kc, grp, lvl);
			if (keysym == NoSymbol) {
				continue;
			}
			for (k=0; k<n; k++) {
				if (keysym == must_have[k]) {
					miss_xkb[k] = 0;
				}
			}
		}
	    }
	}

	for (k=0; k<n; k++) {
		if (miss_xkb[k]) {
			missing_xkb++;
		}
	}

	rfbLog("\n");
	if (missing_xkb < missing_noxkb) {
		rfbLog("XKEYBOARD:\n");
		rfbLog("Switching to -xkb mode to recover these keysyms:\n");
	} else {
		rfbLog("XKEYBOARD: \"must have\" keysyms better accounted"
		    " for\n");
		rfbLog("under -noxkb mode: not switching to -xkb mode:\n");
	}

	rfbLog("   xkb  noxkb   Keysym  (\"X\" means present)\n");
	rfbLog("   ---  -----   -----------------------------\n");
	for (k=0; k<n; k++) {
		char *xx, *xn, *name;

		keysym = must_have[k];
		if (keysym == NoSymbol) {
			continue;
		}
		if (!miss_xkb[k] && !miss_noxkb[k]) {
			continue;
		}
		if (miss_xkb[k]) {
			xx = "   ";
		} else {
			xx = " X ";
		}
		if (miss_noxkb[k]) {
			xn = "   ";
		} else {
			xn = " X ";
		}
		name = XKeysymToString(keysym);
		rfbLog("   %s  %s     0x%lx  %s\n", xx, xn, keysym,
		    name ? name : "null");
	}
	rfbLog("\n");

	if (missing_xkb < missing_noxkb) {
		rfbLog("  If this makes the key mapping worse you can\n");
		rfbLog("  disable it with the \"-noxkb\" option.\n");
		rfbLog("\n");

		use_xkb_modtweak = 1;

	} else {
		rfbLog("  If some keys still cannot be typed, try using"
		    " -xkb.\n");
		rfbLog("  Also, remember \"-remap DEAD\" for accenting"
		    " characters.\n");
	}
	rfbLog("\n");
}

/* sets up all the keymapping info via Xkb API */

static void initialize_xkb_modtweak(void) {
	KeySym ks;
	int kc, grp, lvl, k;
	unsigned int state;

/*
 * Here is a guide:

Workarounds arrays:

multi_key[]     indicates which keycodes have Multi_key (Compose)
                bound to them.
mode_switch[]   indicates which keycodes have Mode_switch (AltGr)
                bound to them.
shift_keys[]    indicates which keycodes have Shift bound to them.
skipkeycode[]   indicates which keycodes are to be skipped
                for any lookups from -skip_keycodes option. 

Groups and Levels, here is an example:
                                                                  
      ^          --------                                      
      |      L2 | A   AE |                                      
    shift       |        |                                      
    level    L1 | a   ae |                                      
                 --------                                      
                  G1  G2                                        
                                                                
                  group ->                                      

Traditionally this it all a key could do.  L1 vs. L2 selected via Shift
and G1 vs. G2 selected via Mode_switch.  Up to 4 Keysyms could be bound
to a key.  See initialize_modtweak() for an example of using that type
of keymap from XGetKeyboardMapping().

Xkb gives us up to 4 groups and 63 shift levels per key, with the
situation being potentially different for each key.  This is complicated,
and I don't claim to understand it all, but in the following we just think
of ranging over the group and level indices as covering all of the cases.
This gives us an accurate view of the keymap.  The main tricky part
is mapping between group+level and modifier state.

On current linux/XFree86 setups (Xkb is enabled by default) the
information from XGetKeyboardMapping() (evidently the compat map)
is incomplete and inaccurate, so we are really forced to use the
Xkb API.

xkbkeysyms[]      For a (keycode,group,level) holds the KeySym (0 for none)
xkbstate[]        For a (keycode,group,level) holds the corresponding
                  modifier state needed to get that KeySym
xkbignore[]       For a (keycode,group,level) which modifiers can be
                  ignored (the 0 bits can be ignored).
xkbmodifiers[]    For the KeySym bound to this (keycode,group,level) store
                  the modifier mask.   
 *
 */

	RAWFB_RET_VOID

	/* initialize all the arrays: */
	for (kc = 0; kc < 0x100; kc++) {
		multi_key[kc] = 0;
		mode_switch[kc] = 0;
		skipkeycode[kc] = 0;
		shift_keys[kc] = 0;

		for (grp = 0; grp < GRP; grp++) {
			for (lvl = 0; lvl < LVL; lvl++) {
				xkbkeysyms[kc][grp][lvl] = NoSymbol;
				xkbmodifiers[kc][grp][lvl] = -1;
				xkbstate[kc][grp][lvl] = -1;
			}
		}
	}

	/*
	 * the array is 256*LVL*GRP, but we can make the searched region
	 * smaller by computing the actual ranges.
	 */
	lvl_max = 0;
	grp_max = 0;
	kc_max = 0;
	kc_min = 0x100;

	/* first keycode for a modifier type (multi_key too) */
	kc1_shift = -1;
	kc1_control = -1;
	kc1_caplock = -1;
	kc1_alt = -1;
	kc1_meta = -1;
	kc1_numlock = -1;
	kc1_super = -1;
	kc1_hyper = -1;
	kc1_mode_switch = -1;
	kc1_iso_level3_shift = -1;
	kc1_multi_key = -1;

	/*
	 * loop over all possible (keycode, group, level) triples
	 * and record what we find for it:
	 */
	if (debug_keyboard) {
		rfbLog("initialize_xkb_modtweak: XKB keycode -> keysyms "
		    "mapping info:\n");
	}
	for (kc = 0; kc < 0x100; kc++) {
	    for (grp = 0; grp < GRP; grp++) {
		for (lvl = 0; lvl < LVL; lvl++) {
			unsigned int ms, mods;
			int state_save = -1, mods_save = -1;
			KeySym ks2;

			/* look up the Keysym, if any */
			ks = XkbKeycodeToKeysym(dpy, kc, grp, lvl);
			xkbkeysyms[kc][grp][lvl] = ks;

			/* if no Keysym, on to next */
			if (ks == NoSymbol) {
				continue;
			}
			/*
			 * for various workarounds, note where these special
			 * keys are bound to.
			 */
			if (ks == XK_Multi_key) {
				multi_key[kc] = lvl+1;
			}
			if (ks == XK_Mode_switch) {
				mode_switch[kc] = lvl+1;
			}
			if (ks == XK_Shift_L || ks == XK_Shift_R) {
				shift_keys[kc] = lvl+1;
			}

			if (ks == XK_Shift_L || ks == XK_Shift_R) {
				if (kc1_shift == -1) {
					kc1_shift = kc;
				}
			}
			if (ks == XK_Control_L || ks == XK_Control_R) {
				if (kc1_control == -1) {
					kc1_control = kc;
				}
			}
			if (ks == XK_Caps_Lock || ks == XK_Caps_Lock) {
				if (kc1_caplock == -1) {
					kc1_caplock = kc;
				}
			}
			if (ks == XK_Alt_L || ks == XK_Alt_R) {
				if (kc1_alt == -1) {
					kc1_alt = kc;
				}
			}
			if (ks == XK_Meta_L || ks == XK_Meta_R) {
				if (kc1_meta == -1) {
					kc1_meta = kc;
				}
			}
			if (ks == XK_Num_Lock) {
				if (kc1_numlock == -1) {
					kc1_numlock = kc;
				}
			}
			if (ks == XK_Super_L || ks == XK_Super_R) {
				if (kc1_super == -1) {
					kc1_super = kc;
				}
			}
			if (ks == XK_Hyper_L || ks == XK_Hyper_R) {
				if (kc1_hyper == -1) {
					kc1_hyper = kc;
				}
			}
			if (ks == XK_Mode_switch) {
				if (kc1_mode_switch == -1) {
					kc1_mode_switch = kc;
				}
			}
			if (ks == XK_ISO_Level3_Shift) {
				if (kc1_iso_level3_shift == -1) {
					kc1_iso_level3_shift = kc;
				}
			}
			if (ks == XK_Multi_key) {	/* not a modifier.. */
				if (kc1_multi_key == -1) {
					kc1_multi_key = kc;
				}
			}

			/*
			 * record maximum extent for group/level indices
			 * and keycode range:
			 */
			if (grp > grp_max) {
				grp_max = grp;
			}
			if (lvl > lvl_max) {
				lvl_max = lvl;
			}
			if (kc > kc_max) {
				kc_max = kc;
			}
			if (kc < kc_min) {
				kc_min = kc;
			}

			/*
			 * lookup on *keysym* (i.e. not kc, grp, lvl)
			 * and get the modifier mask.  this is 0 for
			 * most keysyms, only non zero for modifiers.
			 */
			ms = XkbKeysymToModifiers(dpy, ks);
			xkbmodifiers[kc][grp][lvl] = ms;

			/*
			 * Amusing heuristic (may have bugs).  There are
			 * 8 modifier bits, so 256 possible modifier
			 * states.  We loop over all of them for this
			 * keycode (simulating Key "events") and ask
			 * XkbLookupKeySym to tell us the Keysym.  Once it
			 * matches the Keysym we have for this (keycode,
			 * group, level), gotten via XkbKeycodeToKeysym()
			 * above, we then (hopefully...) know that state
			 * of modifiers needed to generate this keysym.
			 *
			 * Yes... keep your fingers crossed.
			 *
			 * Note that many of the 256 states give the
			 * Keysym, we just need one, and we take the
			 * first one found.
			 */
			state = 0;
			while(state < 256) {
				if (XkbLookupKeySym(dpy, kc, state, &mods,
				    &ks2)) {

					/* save these for workaround below */
					if (state_save == -1) {
						state_save = state;
						mods_save = mods;
					}
					if (ks2 == ks) {
						/*
						 * zero the irrelevant bits
						 * by anding with mods.
						 */
						xkbstate[kc][grp][lvl]
						    = state & mods;
						/*
						 * also remember the irrelevant
						 * bits since it is handy.
						 */
						xkbignore[kc][grp][lvl] = mods;

						break;
					}
				}
				state++;
			}
			if (xkbstate[kc][grp][lvl] == (unsigned int) -1
			    && grp == 1) {
				/*
				 * Hack on Solaris 9 for Mode_switch
				 * for Group2 characters.  We force the 
				 * Mode_switch modifier bit on.
				 * XXX Need to figure out better what is
				 * happening here.  Is compat on somehow??
				 */
				unsigned int ms2;
				ms2 = XkbKeysymToModifiers(dpy, XK_Mode_switch);

				xkbstate[kc][grp][lvl]
				    = (state_save & mods_save) | ms2;

				xkbignore[kc][grp][lvl] = mods_save | ms2;
			}

			if (debug_keyboard) {
				char *str;
				fprintf(stderr, "  %03d  G%d L%d  mod=%s ",
				    kc, grp+1, lvl+1, bitprint(ms, 8));
				fprintf(stderr, "state=%s ",
				    bitprint(xkbstate[kc][grp][lvl], 8));
				fprintf(stderr, "ignore=%s ",
				    bitprint(xkbignore[kc][grp][lvl], 8));
				str = XKeysymToString(ks);
				fprintf(stderr, " ks=0x%08lx \"%s\"\n",
				    ks, str ? str : "null");
			}
		}
	    }
	}

	/*
	 * kc_vec will be used in some places to find modifiers, etc
	 * we apply some permutations to it as workarounds.
	 */
	for (kc = 0; kc < 0x100; kc++) {
		kc_vec[kc] = kc;
	}

	if (kc1_mode_switch != -1 && kc1_iso_level3_shift != -1) {
		if (kc1_mode_switch < kc1_iso_level3_shift) {
			/* we prefer XK_ISO_Level3_Shift: */
			kc_vec[kc1_mode_switch] = kc1_iso_level3_shift;
			kc_vec[kc1_iso_level3_shift] = kc1_mode_switch;
		}
	}
	/* any more? need to watch for undoing the above. */

	/*
	 * process the user supplied -skip_keycodes string.
	 * This is presumably a list if "ghost" keycodes, the X server
	 * thinks they exist, but they do not.  ghosts can lead to
	 * ambiguities in the reverse map: Keysym -> KeyCode + Modstate,
	 * so if we can ignore them so much the better.  Presumably the
	 * user can never generate them from the physical keyboard.
	 * There may be other reasons to deaden some keys.
	 */
	if (skip_keycodes != NULL) {
		char *p, *str = strdup(skip_keycodes);
		p = strtok(str, ", \t\n\r");
		while (p) {
			k = 1;
			if (sscanf(p, "%d", &k) != 1 || k < 0 || k >= 0x100) {
				rfbLogEnable(1);
				rfbLog("invalid skip_keycodes: %s %s\n",
				    skip_keycodes, p);
				clean_up_exit(1);
			}
			skipkeycode[k] = 1;
			p = strtok(NULL, ", \t\n\r");
		}
		free(str);
	}
	if (debug_keyboard) {
		fprintf(stderr, "grp_max=%d lvl_max=%d\n", grp_max, lvl_max);
	}
}

static short **score_hint = NULL;
/*
 * Called on user keyboard input.  Try to solve the reverse mapping
 * problem: KeySym (from VNC client) => KeyCode(s) to press to generate
 * it.  The one-to-many KeySym => KeyCode mapping makes it difficult, as
 * does working out what changes to the modifier keypresses are needed.
 */
static void xkb_tweak_keyboard(rfbBool down, rfbKeySym keysym,
    rfbClientPtr client) {

	int kc, grp, lvl, i, kci;
	int kc_f[0x100], grp_f[0x100], lvl_f[0x100], state_f[0x100], found;
	int ignore_f[0x100];
	unsigned int state = 0;


	/* these are used for finding modifiers, etc */
	XkbStateRec kbstate;
	int got_kbstate = 0;
	int Kc_f, Grp_f = 0, Lvl_f = 0;
#	define KLAST 10
	static int Kc_last_down[KLAST];
	static KeySym Ks_last_down[KLAST];
	static int klast = 0, khints = 1, anydown = 1;
	static int cnt = 0;

	if (!client || !down || !keysym) {} /* unused vars warning: */

	RAWFB_RET_VOID;

        ClientData *cd = (ClientData *) client->clientData;
        

	X_LOCK;

	if (klast == 0) {
		int i, j;
		for (i=0; i<KLAST; i++) {
			Kc_last_down[i] = -1;
			Ks_last_down[i] = NoSymbol;
		}
		if (getenv("NOKEYHINTS")) {
			khints = 0;
		}
		if (getenv("NOANYDOWN")) {
			anydown = 0;
		}
		if (getenv("KEYSDOWN")) {
			klast = atoi(getenv("KEYSDOWN"));
			if (klast < 1) klast = 1;
			if (klast > KLAST) klast = KLAST;
		} else {
			klast = 3;
		}
		if (khints && score_hint == NULL) {
			score_hint = (short **) malloc(0x100 * sizeof(short *));
			for (i=0; i<0x100; i++) {
				score_hint[i] = (short *) malloc(0x100 * sizeof(short));
			}
			
			for (i=0; i<0x100; i++) {
				for (j=0; j<0x100; j++) {
					score_hint[i][j] = -1;
				}
			}
		}
	}
	cnt++;
	if (cnt % 100 && khints && score_hint != NULL) {
		int i, j;
		for (i=0; i<0x100; i++) {
			for (j=0; j<0x100; j++) {
				score_hint[i][j] = -1;
			}
		}
	}

	if (debug_keyboard) {
		char *str = XKeysymToString(keysym);

		if (debug_keyboard > 1) {
			rfbLog("----------start-xkb_tweak_keyboard (%s) "
			    "--------\n", down ? "DOWN" : "UP");
		}

		rfbLog("xkb_tweak_keyboard: %s keysym=0x%x \"%s\"\n",
		    down ? "down" : "up", (int) keysym, str ? str : "null");
	}

	/*
	 * set everything to not-yet-found.
	 * these "found" arrays (*_f) let us dynamically consider the
	 * one-to-many Keysym -> Keycode issue.  we set the size at 256,
	 * but of course only very few will be found.
	 */
	for (i = 0; i < 0x100; i++) {
		kc_f[i]    = -1;
		grp_f[i]   = -1;
		lvl_f[i]   = -1;
		state_f[i] = -1;
		ignore_f[i] = -1;
	}
	found = 0;

	/*
	 * loop over all (keycode, group, level) triples looking for
	 * matching keysyms.  Amazingly this isn't slow (but maybe if
	 * you type really fast...).  Hash lookup into a linked list of
	 * (keycode,grp,lvl) triples would be the way to improve this
	 * in the future if needed.
	 */
	for (kc = kc_min; kc <= kc_max; kc++) {
	    for (grp = 0; grp < grp_max+1; grp++) {
		for (lvl = 0; lvl < lvl_max+1; lvl++) {
			if (keysym != xkbkeysyms[kc][grp][lvl]) {
				continue;
			}
			if (added_keycode_stale(kc, keysym)) {
				continue;
			}
			/*
			 * A second group we filled is for one physical
			 * press; pressing the key without its group would
			 * give the first group's character.
			 */
			if (grp > 0 && physkeys_filled[kc]) {
				continue;
			}
			/* got a keysym match */
			state = xkbstate[kc][grp][lvl];

			if (debug_keyboard > 1) {
				char *s1, *s2;
				s1 = XKeysymToString(XKeycodeToKeysym_wr(dpy,
				    kc, 0));
				if (! s1) s1 = "null";
				s2 = XKeysymToString(keysym);
				if (! s2) s2 = "null";
				fprintf(stderr, "  got match kc=%03d=0x%02x G%d"
				    " L%d  ks=0x%x \"%s\"  (basesym: \"%s\")\n",
				    kc, kc, grp+1, lvl+1, keysym, s2, s1);
				fprintf(stderr, "    need state: %s\n",
				    bitprint(state, 8));
				fprintf(stderr, "    ignorable : %s\n",
				    bitprint(xkbignore[kc][grp][lvl], 8));
			}

			/* save it if state is OK and not told to skip */
			if (state == (unsigned int) -1) {
				continue;
			}
			if (skipkeycode[kc] && debug_keyboard) {
				fprintf(stderr, "    xxx skipping keycode: %d "
				   "G%d/L%d\n", kc, grp+1, lvl+1);
			}
			if (skipkeycode[kc]) {
				continue;
			}
			if (found > 0 && kc == kc_f[found-1]) {
				/* ignore repeats for same keycode */
				continue;
			}
			kc_f[found] = kc;
			grp_f[found] = grp;
			lvl_f[found] = lvl;
			state_f[found] = state;
			ignore_f[found] = xkbignore[kc][grp][lvl];
			found++;
		}
	    }
	}

#define PKBSTATE  \
	fprintf(stderr, "    --- current mod state:\n"); \
	fprintf(stderr, "    mods      : %s\n", bitprint(kbstate.mods, 8)); \
	fprintf(stderr, "    base_mods : %s\n", bitprint(kbstate.base_mods, 8)); \
	fprintf(stderr, "    latch_mods: %s\n", bitprint(kbstate.latched_mods, 8)); \
	fprintf(stderr, "    lock_mods : %s\n", bitprint(kbstate.locked_mods, 8)); \
	fprintf(stderr, "    compat    : %s\n", bitprint(kbstate.compat_state, 8));

	/*
	 * Now get the current state of the keyboard from the X server.
	 * This seems to be the safest way to go as opposed to our
	 * keeping track of the modifier state on our own.  Again,
	 * this is fortunately not too slow.
	 */

	if (debug_keyboard > 1) {
		/* get state early for debug output */
                if(use_multipointer)
                  XkbGetState(dpy, cd->kbd_id, &kbstate);
                else
                  XkbGetState(dpy, XkbUseCoreKbd, &kbstate);
		got_kbstate = 1;
		PKBSTATE
	}

	if (!found && add_keysyms && keysym && ! IsModifierKey(keysym)) {
		int new_kc = down ? add_keysym(keysym) : added_keycode_for(keysym);
		keymap_settle();
		if (new_kc == 0 && ! down && sloppy_keys) {
			/* let -sloppy_keys send it to the one key that is down */
			int sloppy_kc;
			if (sloppy_key_check(0, down, keysym, &sloppy_kc)) {
				new_kc = sloppy_kc;
			}
		}
		if (new_kc != 0) {
			found = 1;
			kc_f[0] = new_kc;
			grp_f[0] = 0; 
			lvl_f[0] = 0; 
			state_f[0] = 0;
		}
	}

	if (!found && debug_keyboard) {
		char *str = XKeysymToString(keysym);
		fprintf(stderr, "    *** NO key found for: 0x%x %s  "
		    "*keystroke ignored*\n", keysym, str ? str : "null");
	}
	if (!found) {
		X_UNLOCK;
		return;
	}

	/* 
	 * we try to optimize here if found > 1
	 * e.g. minimize lvl or grp, or other things to give
	 * "safest" scenario to simulate the keystrokes.
	 */

	if (found > 1) {
		if (down) {
			int l, score[0x100];
			int best = 0, best_score = -1;
			/* need to break the tie... */
			if (! got_kbstate) {
                               if(use_multipointer)
                                 XkbGetState(dpy, cd->kbd_id, &kbstate);
                               else
                                 XkbGetState(dpy, XkbUseCoreKbd, &kbstate);
                               got_kbstate = 1;
			}
			if (khints && keysym < 0x100) {
				int ks = (int) keysym, j;
				for (j=0; j< 0x100; j++) {
					score_hint[ks][j] = -1;
				}
			}
			for (l=0; l < found; l++) {
				int myscore = 0, b = 0x1, i;
				int curr, curr_state = kbstate.mods;
				int need, need_state = state_f[l];
				int ignore_state = ignore_f[l];

				/* see how many modifiers need to be changed */
				for (i=0; i<8; i++) {
					curr = b & curr_state;
					need = b & need_state;
					if (! (b & ignore_state)) {
						;
					} else if (curr == need) {
						;
					} else {
						myscore++;
					}
					b = b << 1;
				}
				myscore *= 100;

				/* throw in some minimization of lvl too: */
				myscore += 2*lvl_f[l] + grp_f[l];

				/*
				 * XXX since we now internally track
				 * keycode_state[], we could throw that into
				 * the score as well.  I.e. if it is already
				 * down, it is pointless to think we can
				 * press it down further!  E.g.
				 *   myscore += 1000 * keycode_state[kc_f[l]];
				 * Also could watch multiple modifier
				 * problem, e.g. Shift+key -> Alt
				 * keycode = 125 on my keyboard.
				 */

				score[l] = myscore;
				if (debug_keyboard > 1) {
					fprintf(stderr, "    *** score for "
					    "keycode %03d: %4d\n",
					    kc_f[l], myscore);
				}
				if (khints && keysym < 0x100 && kc_f[l] < 0x100) {
					score_hint[(int) keysym][kc_f[l]] = (short) score[l];
				}
			}
			for (l=0; l < found; l++) {
				int myscore = score[l];
				if (best_score == -1 || myscore < best_score) {
					best = l;
					best_score = myscore;
				}
			}
			Kc_f = kc_f[best];
			Grp_f = grp_f[best];
			Lvl_f = lvl_f[best];
			state = state_f[best];
			
		} else {
			/* up */
			int i, Kc_loc = -1;
			Kc_f = -1;

			/* first try the scores we remembered when the key went down: */
			if (khints && keysym < 0x100) {
				/* low keysyms, ascii, only */
				int ks = (int) keysym;
				int ok = 1, lbest = 0, l;
				short sbest = -1;
				for (l=0; l < found; l++) {
					if (kc_f[l] < 0x100) {
						int key = (int) kc_f[l];
						if (! keycode_state[key]) {
							continue;
						}
						if (score_hint[ks][key] < 0) {
							ok = 0;
							break;
						}
						if (sbest < 0 || score_hint[ks][key] < sbest) {
							sbest = score_hint[ks][key];
							lbest = l;
						}
					} else {
						ok = 0;
						break;
					}
				}
				if (ok && sbest != -1) {
					Kc_f = kc_f[lbest];
				}
				if (debug_keyboard && Kc_f != -1) {
					fprintf(stderr, "    UP: found via score_hint, s/l=%d/%d\n",
					    sbest, lbest);
				}
			}

			/* next look at our list of recently pressed down keys */
			if (Kc_f == -1) {
				for (i=klast-1; i>=0; i--) {
					/*
					 * some people type really fast and leave
					 * lots of keys down before releasing
					 * them.  this gives problem on weird
					 * qwerty+dvorak keymappings where each
					 * alpha character is on TWO keys.
					 */
					if (keysym == Ks_last_down[i]) {
						int l;
						for (l=0; l < found; l++) {
							if (Kc_last_down[i] == kc_f[l]) {
								int key = (int) kc_f[l];
								if (keycode_state[key]) {
									Kc_f = Kc_last_down[i];
									Kc_loc = i;
									break;
								}
							}
						}
					}
					if (Kc_f != -1) {
						break;
					}
				}
				if (debug_keyboard && Kc_f != -1) {
					fprintf(stderr, "    UP: found via klast, i=%d\n", Kc_loc);
				}
			}

			/* next just check for "best" one that is down */
			if (Kc_f == -1 && anydown) {
				int l;
				int best = -1, lbest = 0;
				/*
				 * If it is already down, that is
				 * a great hint.  Use it.
				 *
				 * note: keycode_state is internal and
				 * ignores someone pressing keys on the
				 * physical display (but is updated
				 * periodically to clean out stale info).
				 */
				for (l=0; l < found; l++) {
					int key = (int) kc_f[l];
					int j, jmatch = -1;

					if (! keycode_state[key]) {
						continue;
					}
					/* break ties based on lowest XKeycodeToKeysym index */
					for (j=0; j<8; j++) {
						KeySym ks = XKeycodeToKeysym_wr(dpy, kc_f[l], j);
						if (ks != NoSymbol && ks == keysym) {
							jmatch = j;
							break;
						}
					}
					if (jmatch == -1) {
						continue;
					}
					if (best == -1 || jmatch < best) {
						best = jmatch;
						lbest = l;
					}
				}
				if (best != -1) {
					Kc_f = kc_f[lbest];
				}
				if (debug_keyboard && Kc_f != -1) {
					fprintf(stderr, "    UP: found via downlist, l=%d\n", lbest);
				}
			}

			/* next, use the first one found that is down */
			if (Kc_f == -1) {
				int l;
				for (l=0; l < found; l++) {
					int key = (int) kc_f[l];
					if (keycode_state[key]) {
						Kc_f = kc_f[l];
						break;
					}
				}
				if (debug_keyboard && Kc_f != -1) {
					fprintf(stderr, "    UP: set to first one down, kc_f[%d]!!\n", l);
				}
			}

			/* last, use the first one found */
			if (Kc_f == -1) {
				/* hope for the best... XXX check mods */
				Kc_f = kc_f[0];
				if (debug_keyboard && Kc_f != -1) {
					fprintf(stderr, "    UP: set to first one at all, kc_f[0]!!\n");
				}
			}
		}
	} else {
		Kc_f = kc_f[0];
		Grp_f = grp_f[0];
		Lvl_f = lvl_f[0];
		state = state_f[0];
	}

	if (debug_keyboard && found > 1) {
		int l;
		char *str;
		fprintf(stderr, "    *** found more than one keycode: ");
		for (l = 0; l < found; l++) {
			fprintf(stderr, "%03d ", kc_f[l]);
		}
		for (l = 0; l < found; l++) {
			str = XKeysymToString(XKeycodeToKeysym_wr(dpy,kc_f[l],0));
			fprintf(stderr, " \"%s\"", str ? str : "null");
		}
		fprintf(stderr, ", picked this one: %03d  (last down: %03d)\n",
		    Kc_f, Kc_last_down[0]);
	}

	if (sloppy_keys) {
		int new_kc;
		if (sloppy_key_check(Kc_f, down, keysym, &new_kc)) {
			Kc_f = new_kc;
		}
	}

	if (down) {
		/*
		 * need to set up the mods for tweaking and other workarounds
		 */
		int needmods[8], sentmods[8], Ilist[8], keystate[256];
		int involves_multi_key, shift_is_down;
		int i, j, b, curr, need;
		unsigned int ms;
		KeySym ks;
		Bool dn;

		/* remember these to aid the subsequent up case: */
		for (i=KLAST-1; i >= 1; i--) {
			Ks_last_down[i] = Ks_last_down[i-1];
			Kc_last_down[i] = Kc_last_down[i-1];
		}
		Ks_last_down[0] = keysym;
		Kc_last_down[0] = Kc_f;

		if (! got_kbstate) {
			/* get the current modifier state if we haven't yet */
			 if(use_multipointer)
                           XkbGetState(dpy, cd->kbd_id, &kbstate);
                         else
                           XkbGetState(dpy, XkbUseCoreKbd, &kbstate);
                         got_kbstate = 1;
		}

		/*
		 * needmods[] whether or not that modifier bit needs
		 *            something done to it. 
		 *            < 0 means no,
		 *            0   means needs to go up.
		 *            1   means needs to go down.
		 *
		 * -1, -2, -3 are used for debugging info to indicate
		 * why nothing needs to be done with the modifier, see below.
		 *
		 * sentmods[] is the corresponding keycode to use
		 * to achieve the needmods[] requirement for the bit.
		 */

		for (i=0; i<8; i++) {
			needmods[i] = -1;
			sentmods[i] = 0;
		}

		/*
		 * Loop over the 8 modifier bits and check if the current
		 * setting is what we need it to be or whether it should
		 * be changed (by us sending some keycode event)
		 *
		 * If nothing needs to be done to it record why:
		 *   -1  the modifier bit is ignored.
		 *   -2  the modifier bit is ignored, but is correct anyway.
		 *   -3  the modifier bit is correct.
		 */

		b = 0x1;
		for (i=0; i<8; i++) {
			curr = b & kbstate.mods;
			need = b & state;

			if (! (b & xkbignore[Kc_f][Grp_f][Lvl_f])) {
				/* irrelevant modifier bit */
				needmods[i] = -1;
				if (curr == need) needmods[i] = -2;
			} else if (curr == need) {
				/* already correct */
				needmods[i] = -3;
			} else if (! curr && need) {
				/* need it down */
				needmods[i] = 1;
			} else if (curr && ! need) {
				/* need it up */
				needmods[i] = 0;
			}

			b = b << 1;
		}

		/*
		 * Again we dynamically probe the X server for information,
		 * this time for the state of all the keycodes.  Useful
		 * info, and evidently is not too slow...
		 */
		get_keystate(keystate);

		/*
		 * We try to determine if Shift is down (since that can
		 * screw up ISO_Level3_Shift manipulations).
		 */
		shift_is_down = 0;

		for (kc = kc_min; kc <= kc_max; kc++) {
			if (skipkeycode[kc] && debug_keyboard) {
				fprintf(stderr, "    xxx skipping keycode: "
				    "%d\n", kc);
			}
			if (skipkeycode[kc]) {
				continue;
			}
			if (shift_keys[kc] && keystate[kc]) {
				shift_is_down = kc;
				break;
			}
		}

		/*
		 * Now loop over the modifier bits and try to deduce the
		 * keycode presses/release require to match the desired
		 * state.
		 */
		for (i=0; i<8; i++) {
			if (needmods[i] < 0 && debug_keyboard > 1) {
				int k = -needmods[i] - 1;
				char *words[] = {"ignorable",
				    "bitset+ignorable", "bitset"};
				fprintf(stderr, "    +++ needmods: mod=%d is "
				    "OK  (%s)\n", i, words[k]);
			}
			if (needmods[i] < 0) {
				continue;
			}

			b = 1 << i;

			if (debug_keyboard > 1) {
				fprintf(stderr, "    +++ needmods: mod=%d %s "
				    "need it to be: %d %s\n", i, bitprint(b, 8),
				    needmods[i], needmods[i] ? "down" : "up");
			}

			/*
			 * Again, an inefficient loop, this time just
			 * looking for modifiers...
			 * 
			 * note the use of kc_vec to prefer XK_ISO_Level3_Shift
			 * over XK_Mode_switch.
			 */
			for (kci = kc_min; kci <= kc_max; kci++) {
			  for (grp = 0; grp < grp_max+1; grp++) {
			    for (lvl = 0; lvl < lvl_max+1; lvl++) {
				int skip = 1, dbmsg = 0;

				kc = kc_vec[kci];

				ms = xkbmodifiers[kc][grp][lvl];
				if (! ms || ms != (unsigned int) b) {
					continue;
				}

				if (skipkeycode[kc] && debug_keyboard) {
				    fprintf(stderr, "    xxx skipping keycode:"
					" %d G%d/L%d\n", kc, grp+1, lvl+1);
				}
				if (skipkeycode[kc]) {
					continue;
				}

				ks = xkbkeysyms[kc][grp][lvl];
				if (! ks) {
					continue;
				}

				if (ks == XK_Shift_L) {
					skip = 0;
				} else if (ks == XK_Shift_R) {
					skip = 0;
				} else if (ks == XK_Mode_switch) {
					skip = 0;
				} else if (ks == XK_ISO_Level3_Shift) {
					skip = 0;
				}

				if (watch_capslock && kbstate.locked_mods & LockMask) {
				    if (keysym >= 'A' && keysym <= 'Z') {
					if (ks == XK_Shift_L || ks == XK_Shift_R) {
						if (debug_keyboard > 1) {
							fprintf(stderr, "    A-Z caplock skip Shift\n");
						}
						skip = 1;
					} else if (ks == XK_Caps_Lock) {
						if (debug_keyboard > 1) {
							fprintf(stderr, "    A-Z caplock noskip CapsLock\n");
						}
						skip = 0;
					}
				    }
				}
				/*
				 * Alt, Meta, Control, Super,
				 * Hyper, Num, Caps are skipped.
				 *
				 * XXX need more work on Locks,
				 * and non-standard modifiers.
				 * (e.g. XF86_Next_VMode using
				 * Ctrl+Alt)
				 */
				if (debug_keyboard > 1) {
					char *str = XKeysymToString(ks);
					int kt = keystate[kc];
					fprintf(stderr, "    === for mod=%s "
					    "found kc=%03d/G%d/L%d it is %d "
					    "%s skip=%d (%s)\n", bitprint(b,8),
					    kc, grp+1, lvl+1, kt, kt ?
					    "down" : "up  ", skip, str ?
					    str : "null");
				}

				if (! skip && needmods[i] !=
				    keystate[kc] && sentmods[i] == 0) {
					sentmods[i] = kc;
					dbmsg = 1;
				}

				if (debug_keyboard > 1 && dbmsg) {
					int nm = needmods[i];
					fprintf(stderr, "    >>> we choose "
					    "kc=%03d=0x%02x to change it to: "
					    "%d %s\n", kc, kc, nm, nm ?
					    "down" : "up");
				}
					
			    }
			  }
			}
		}
		for (i=0; i<8; i++) {
			/*
			 * reverse order is useful for tweaking
			 * ISO_Level3_Shift before Shift, but assumes they
			 * are in that order (i.e. Shift is first bit).
			 */
			int reverse = 1;
			if (reverse) {
				Ilist[i] = 7 - i;
			} else {
				Ilist[i] = i;
			}
		}

		/*
		 * check to see if Multi_key is bound to one of the Mods
		 * we have to tweak
		 */
		involves_multi_key = 0;
		for (j=0; j<8; j++) {
			i = Ilist[j];
			if (sentmods[i] == 0) continue;
			dn = (Bool) needmods[i];
			if (!dn) continue;
			if (multi_key[sentmods[i]]) {
				involves_multi_key = i+1;
			}
		}

		if (involves_multi_key && shift_is_down && needmods[0] < 0) {
			/*
			 * Workaround for Multi_key and shift.
			 * Assumes Shift is bit 1 (needmods[0])
			 */
			if (debug_keyboard) {
				fprintf(stderr, "    ^^^ trying to avoid "
				    "inadvertent Multi_key from Shift "
				    "(doing %03d up now)\n", shift_is_down);
			}
			physkeys_xtest(cd->kbd_id, shift_is_down, False);
		} else {
			involves_multi_key = 0;
		}

		for (j=0; j<8; j++) {
			/* do the Mod ups */
			i = Ilist[j];
			if (sentmods[i] == 0) continue;
			dn = (Bool) needmods[i];
			if (dn) continue;
			physkeys_xtest(cd->kbd_id, sentmods[i], dn);
		}
		for (j=0; j<8; j++) {
			/* next, do the Mod downs */
			i = Ilist[j];
			if (sentmods[i] == 0) continue;
			dn = (Bool) needmods[i];
			if (!dn) continue;
			physkeys_xtest(cd->kbd_id, sentmods[i], dn);
		}

		if (involves_multi_key) {
			/*
			 * Reverse workaround for Multi_key and shift.
			 */
			if (debug_keyboard) {
				fprintf(stderr, "    vvv trying to avoid "
				    "inadvertent Multi_key from Shift "
				    "(doing %03d down now)\n", shift_is_down);
			}
			physkeys_xtest(cd->kbd_id, shift_is_down, True);
		}

		/*
		 * With the above modifier work done, send the actual keycode:
		 */
		physkeys_xtest(cd->kbd_id, Kc_f, (Bool) down);

		/*
		 * Now undo the modifier work:
		 */
		for (j=7; j>=0; j--) {
			/* reverse Mod downs we did */
			i = Ilist[j];
			if (sentmods[i] == 0) continue;
			dn = (Bool) needmods[i];
			if (!dn) continue;
			physkeys_xtest(cd->kbd_id, sentmods[i], !dn);
		}
		for (j=7; j>=0; j--) {
			/* finally reverse the Mod ups we did */
			i = Ilist[j];
			if (sentmods[i] == 0) continue;
			dn = (Bool) needmods[i];
			if (dn) continue;
			physkeys_xtest(cd->kbd_id, sentmods[i], !dn);
		}

	} else { /* for up case, hopefully just need to pop it up: */

               physkeys_xtest(cd->kbd_id, Kc_f, (Bool) down);
	}
	X_UNLOCK;
}
#endif

/*
 * For tweaking modifiers wrt the Alt-Graph key, etc.
 */
#define LEFTSHIFT 1
#define RIGHTSHIFT 2
#define ALTGR 4
static char mod_state = 0;

static char modifiers[0x100];
static KeyCode keycodes[0x100];
static KeyCode left_shift_code, right_shift_code, altgr_code, iso_level3_code;

/* workaround for X11R5, Latin 1 only */
#ifndef XConvertCase
#define XConvertCase(sym, lower, upper) \
*(lower) = sym; \
*(upper) = sym; \
if (sym >> 8 == 0) { \
    if ((sym >= XK_A) && (sym <= XK_Z)) \
        *(lower) += (XK_a - XK_A); \
    else if ((sym >= XK_a) && (sym <= XK_z)) \
        *(upper) -= (XK_a - XK_A); \
    else if ((sym >= XK_Agrave) && (sym <= XK_Odiaeresis)) \
        *(lower) += (XK_agrave - XK_Agrave); \
    else if ((sym >= XK_agrave) && (sym <= XK_odiaeresis)) \
        *(upper) -= (XK_agrave - XK_Agrave); \
    else if ((sym >= XK_Ooblique) && (sym <= XK_Thorn)) \
        *(lower) += (XK_oslash - XK_Ooblique); \
    else if ((sym >= XK_oslash) && (sym <= XK_thorn)) \
        *(upper) -= (XK_oslash - XK_Ooblique); \
}
#endif

char *short_kmbcf(char *str) {
	int i, saw_k = 0, saw_m = 0, saw_b = 0, saw_c = 0, saw_f = 0, n = 10;
	char *p, tmp[10];
	
	for (i=0; i<n; i++) {
		tmp[i] = '\0';
	}

	p = str;
	i = 0;
	while (*p) {
		if ((*p == 'K' || *p == 'k') && !saw_k) {
			tmp[i++] = 'K';
			saw_k = 1;
		} else if ((*p == 'M' || *p == 'm') && !saw_m) {
			tmp[i++] = 'M';
			saw_m = 1;
		} else if ((*p == 'B' || *p == 'b') && !saw_b) {
			tmp[i++] = 'B';
			saw_b = 1;
		} else if ((*p == 'C' || *p == 'c') && !saw_c) {
			tmp[i++] = 'C';
			saw_c = 1;
		} else if ((*p == 'F' || *p == 'f') && !saw_f) {
			tmp[i++] = 'F';
			saw_f = 1;
		}
		p++;
	}
	return(strdup(tmp));
}

void initialize_allowed_input(void) {
	char *str;

	if (allowed_input_normal) {
		free(allowed_input_normal);
		allowed_input_normal = NULL;
	}
	if (allowed_input_view_only) {
		free(allowed_input_view_only);
		allowed_input_view_only = NULL;
	}

	if (! allowed_input_str) {
		allowed_input_normal = strdup("KMBCF");
		allowed_input_view_only = strdup("");
	} else {
		char *p, *str = strdup(allowed_input_str);
		p = strchr(str, ',');
		if (p) {
			allowed_input_view_only = strdup(p+1);
			*p = '\0';
			allowed_input_normal = strdup(str);
		} else {
			allowed_input_normal = strdup(str);
			allowed_input_view_only = strdup("");
		}
		free(str);
	}

	/* shorten them */
	str = short_kmbcf(allowed_input_normal);
	free(allowed_input_normal);
	allowed_input_normal = str;

	str = short_kmbcf(allowed_input_view_only);
	free(allowed_input_view_only);
	allowed_input_view_only = str;

	if (screen) {
		rfbClientIteratorPtr iter;
		rfbClientPtr cl;

		iter = rfbGetClientIterator(screen);
		while( (cl = rfbClientIteratorNext(iter)) ) {
			ClientData *cd = (ClientData *) cl->clientData;

			if (! cd) {
				continue;
			}
#if 0
rfbLog("cd: %p\n", cd);
rfbLog("cd->input: %s\n", cd->input);
rfbLog("cd->login_viewonly: %d\n", cd->login_viewonly);
rfbLog("allowed_input_view_only: %s\n", allowed_input_view_only);
#endif

			if (cd->input[0] == '=') {
				;	/* custom setting */
			} else if (cd->login_viewonly) {
				if (*allowed_input_view_only != '\0') {
					cl->viewOnly = FALSE;
					cd->input[0] = '\0';
					strncpy(cd->input,
					    allowed_input_view_only, CILEN);
				} else {
					cl->viewOnly = TRUE;
				}
			} else {
				if (allowed_input_normal) {
					cd->input[0] = '\0';
					strncpy(cd->input,
					    allowed_input_normal, CILEN);
				}
			}
		}
		rfbReleaseClientIterator(iter);
	}
}

void initialize_modtweak(void) {
#if NO_X11
	RAWFB_RET_VOID
	return;
#else
	KeySym keysym, *keymap;
	int i, j, minkey, maxkey, syms_per_keycode;
	int use_lowest_index = 0;

	if (use_xkb_modtweak) {
		initialize_xkb_modtweak();
		return;
	}
	memset(modifiers, -1, sizeof(modifiers));
	for (i=0; i<0x100; i++) {
		keycodes[i] = NoSymbol;
	}

	RAWFB_RET_VOID

	if (getenv("MODTWEAK_LOWEST")) {
		use_lowest_index = 1;
	}

	X_LOCK;
	XDisplayKeycodes(dpy, &minkey, &maxkey);

	keymap = XGetKeyboardMapping(dpy, minkey, (maxkey - minkey + 1),
	    &syms_per_keycode);

	/* handle alphabetic char with only one keysym (no upper + lower) */
	for (i = minkey; i <= maxkey; i++) {
		KeySym lower, upper;
		/* 2nd one */
		keysym = keymap[(i - minkey) * syms_per_keycode + 1];
		if (keysym != NoSymbol) {
			continue;
		}
		/* 1st one */
		keysym = keymap[(i - minkey) * syms_per_keycode + 0];
		if (keysym == NoSymbol) {
			continue;
		}
		XConvertCase(keysym, &lower, &upper);
		if (lower != upper) {
			keymap[(i - minkey) * syms_per_keycode + 0] = lower;
			keymap[(i - minkey) * syms_per_keycode + 1] = upper;
		}
	}
	for (i = minkey; i <= maxkey; i++) {
		if (debug_keyboard) {
			if (i == minkey) {
				rfbLog("initialize_modtweak: keycode -> "
				    "keysyms mapping info:\n");
			}
			fprintf(stderr, "  %03d  ", i);
		}
		for (j = 0; j < syms_per_keycode; j++) {
			if (debug_keyboard) {
				char *sym;
#if 0
				sym =XKeysymToString(XKeycodeToKeysym_wr(dpy,i,j));
#else
				keysym = keymap[(i-minkey)*syms_per_keycode+j];
				sym = XKeysymToString(keysym);
#endif
				fprintf(stderr, "%-18s ", sym ? sym : "null");
				if (j == syms_per_keycode - 1) {
					fprintf(stderr, "\n");
				}
			}
			if (j >= 4) {
				/*
				 * Something wacky in the keymapping.
				 * Ignore these non Shift/AltGr chords
				 * for now... n.b. we try to automatically
				 * switch to -xkb for this case.
				 */
				continue;
			}
			keysym = keymap[ (i - minkey) * syms_per_keycode + j ];
			if ( keysym >= ' ' && keysym < 0x100
			    && i == XKeysymToKeycode(dpy, keysym) ) {
				if (use_lowest_index && keycodes[keysym] != NoSymbol) {
					continue;
				}
				keycodes[keysym] = i;
				modifiers[keysym] = j;
			}
		}
	}

	left_shift_code = XKeysymToKeycode(dpy, XK_Shift_L);
	right_shift_code = XKeysymToKeycode(dpy, XK_Shift_R);
	altgr_code = XKeysymToKeycode(dpy, XK_Mode_switch);
	iso_level3_code = NoSymbol;
#ifdef XK_ISO_Level3_Shift
	iso_level3_code = XKeysymToKeycode(dpy, XK_ISO_Level3_Shift);
#endif

	XFree_wr ((void *) keymap);

	X_UNLOCK;
#endif	/* NO_X11 */
}

/*
 * does the actual tweak:
 */
static void tweak_mod(signed char mod, rfbBool down, int dev_id) {
	rfbBool is_shift = mod_state & (LEFTSHIFT|RIGHTSHIFT);
	Bool dn = (Bool) down;
	KeyCode altgr = altgr_code;

	RAWFB_RET_VOID

	if (mod < 0) {
		if (debug_keyboard) {
			rfbLog("tweak_mod: Skip:  down=%d index=%d\n", down,
			    (int) mod);
		}
		return;
	}
	if (debug_keyboard) {
		rfbLog("tweak_mod: Start:  down=%d index=%d mod_state=0x%x"
		    " is_shift=%d\n", down, (int) mod, (int) mod_state,
		    is_shift);
	}

	if (use_iso_level3 && iso_level3_code) {
		altgr = iso_level3_code;
	}

	X_LOCK;
	if (is_shift && mod != 1) {
	    if (mod_state & LEFTSHIFT) {
              XTestFakeKeyEvent_wr(dpy, dev_id, left_shift_code, !dn, CurrentTime);
	    }
	    if (mod_state & RIGHTSHIFT) {
              XTestFakeKeyEvent_wr(dpy, dev_id, right_shift_code, !dn, CurrentTime);
	    }
	}
	if ( ! is_shift && mod == 1 ) {
          XTestFakeKeyEvent_wr(dpy, dev_id, left_shift_code, dn, CurrentTime);
	}
	if ( altgr && (mod_state & ALTGR) && mod != 2 ) {
          XTestFakeKeyEvent_wr(dpy, dev_id, altgr, !dn, CurrentTime);
	}
	if ( altgr && ! (mod_state & ALTGR) && mod == 2 ) {
          XTestFakeKeyEvent_wr(dpy, dev_id, altgr, dn, CurrentTime);
	}
	X_UNLOCK;

	if (debug_keyboard) {
		rfbLog("tweak_mod: Finish: down=%d index=%d mod_state=0x%x"
		    " is_shift=%d\n", down, (int) mod, (int) mod_state,
		    is_shift);
	}
}

/*
 * tweak the modifier under -modtweak
 */
static void modifier_tweak_keyboard(rfbBool down, rfbKeySym keysym,
    rfbClientPtr client) {
#if NO_X11
	RAWFB_RET_VOID
	if (!down || !keysym || !client) {}
	return;
#else
	KeyCode k;
	int tweak = 0;
        ClientData *cd = (ClientData *) client->clientData;

	RAWFB_RET_VOID

	if (use_xkb_modtweak) {
		xkb_tweak_keyboard(down, keysym, client);
		return;
	}
	if (debug_keyboard) {
		rfbLog("modifier_tweak_keyboard: %s keysym=0x%x\n",
		    down ? "down" : "up", (int) keysym);
	}

#define ADJUSTMOD(sym, state) \
	if (keysym == sym) { \
		if (down) { \
			mod_state |= state; \
		} else { \
			mod_state &= ~state; \
		} \
	}

	ADJUSTMOD(XK_Shift_L, LEFTSHIFT)
	ADJUSTMOD(XK_Shift_R, RIGHTSHIFT)
	ADJUSTMOD(XK_Mode_switch, ALTGR)

	if ( down && keysym >= ' ' && keysym < 0x100 ) {
		unsigned int state = 0;
		tweak = 1;
		if (watch_capslock && keysym >= 'A' && keysym <= 'Z') {
			X_LOCK;
			state = mask_state();
			X_UNLOCK;
		}
		if (state & LockMask) {
			/* capslock set for A-Z, so no tweak */
			X_LOCK;
			k = XKeysymToKeycode(dpy, (KeySym) keysym);
			X_UNLOCK;
			tweak = 0;
		} else {
                        tweak_mod(modifiers[keysym], True, cd->kbd_id);
			k = keycodes[keysym];
		}
	} else {
		X_LOCK;
		k = XKeysymToKeycode(dpy, (KeySym) keysym);
		X_UNLOCK;
	}
	X_LOCK;
	if (k != NoSymbol && added_keycode_stale((int) k, keysym)) {
		k = NoSymbol;
	}
	if (k == NoSymbol && add_keysyms && ! IsModifierKey(keysym)) {
		int new_kc = down ? add_keysym(keysym) : added_keycode_for(keysym);
		if (new_kc) {
			k = new_kc;
		}
	}
	keymap_settle();
	X_UNLOCK;

	if (sloppy_keys) {
		int new_kc;
		if (sloppy_key_check((int) k, down, keysym, &new_kc)) {
			k = (KeyCode) new_kc;
		}
	}

	if (debug_keyboard) {
		char *str = XKeysymToString(keysym);
		rfbLog("modifier_tweak_keyboard: KeySym 0x%x \"%s\" -> "
		    "KeyCode 0x%x%s\n", (int) keysym, str ? str : "null",
		    (int) k, k ? "" : " *ignored*");
	}
	if ( k != NoSymbol ) {
		X_LOCK;
		XTestFakeKeyEvent_wr(dpy, cd->kbd_id,  k, (Bool) down, CurrentTime);
		X_UNLOCK;
	}

	if ( tweak ) {
             tweak_mod(modifiers[keysym], False, cd->kbd_id);
	}
#endif	/* NO_X11 */
}

void initialize_keyboard_and_pointer(void) {

#ifdef MACOSX
	if (macosx_console) {
		initialize_remap(remap_file);
		initialize_pointer_map(pointer_remap);
	}
#endif

	RAWFB_RET_VOID

	if (use_modifier_tweak) {
		initialize_modtweak();
	}

	initialize_remap(remap_file);
	initialize_pointer_map(pointer_remap);

	X_LOCK;
	clear_modifiers(1);
	if (clear_mods == 1) {
		clear_modifiers(0);
	}
	if (clear_mods == 3) {
		clear_locks();
	}
	X_UNLOCK;
}

void get_allowed_input(rfbClientPtr client, allowed_input_t *input) {
	ClientData *cd;
	char *str;

	input->keystroke = 0;
	input->motion    = 0;
	input->button    = 0;
	input->clipboard = 0;
	input->files     = 0;

	if (! client) {
		input->keystroke = 1;
		input->motion    = 1;
		input->button    = 1;
		input->clipboard = 1;
		input->files     = 1;
		return;
	}

	cd = (ClientData *) client->clientData;

	if (! cd) {
		return;
	}
	
	if (cd->input[0] != '-') {
		str = cd->input;
	} else if (client->viewOnly) {
		if (allowed_input_view_only) {
			str = allowed_input_view_only;
		} else {
			str = "";
		}
	} else {
		if (allowed_input_normal) {
			str = allowed_input_normal;
		} else {
			str = "KMBCF";
		}
	}
if (0) fprintf(stderr, "GAI: %s - %s\n", str, cd->input);

	while (*str) {
		if (*str == 'K') {
			input->keystroke = 1;
		} else if (*str == 'M') {
			input->motion = 1;
		} else if (*str == 'B') {
			input->button = 1;
		} else if (*str == 'C') {
			input->clipboard = 1;
		} else if (*str == 'F') {
			input->files = 1;
		}
		str++;
	}
}

static void apply_remap(rfbKeySym *keysym, int *isbutton) {
	if (keyremaps) {
		keyremap_t *remap = keyremaps;
		while (remap != NULL) {
			if (remap->before == *keysym) {
				*keysym = remap->after;
				*isbutton = remap->isbutton;
				if (debug_keyboard) {
					char *str1, *str2;
					X_LOCK;
					str1 = XKeysymToString(remap->before);
					str2 = XKeysymToString(remap->after);
					rfbLog("keyboard(): remapping keysym: "
					    "0x%x \"%s\" -> 0x%x \"%s\"\n",
					    (int) remap->before,
					    str1 ? str1 : "null",
					    (int) remap->after,
					    remap->isbutton ? "button" :
					    str2 ? str2 : "null");
					X_UNLOCK;
				}
				break;
			}
			remap = remap->next;
		}
	}
}

/* for -pipeinput mode */
static void pipe_keyboard(rfbBool down, rfbKeySym keysym, rfbClientPtr client) {
	int can_input = 0, uid = 0, isbutton = 0;
	allowed_input_t input;
	char *name;
	ClientData *cd = (ClientData *) client->clientData;

	apply_remap(&keysym, &isbutton);

	if (isbutton) {
		int mask, button = (int) keysym;
		int x = cursor_x, y = cursor_y;
		char *b, bstr[32];
				
		if (!down) {
			return;
		}
		if (debug_keyboard) {
			rfbLog("keyboard(): remapping keystroke to button %d"
			    " click\n", button);
		}
		dtime0(&last_key_to_button_remap_time);

		/*
		 * This in principle can be a little dicey... i.e. even
		 * remap the button click to keystroke sequences!
		 * Usually just will simulate the button click.
		 */

		/* loop over possible multiclicks: Button123 */
		sprintf(bstr, "%d", button);
		b = bstr;
		while (*b != '\0') {
			char t[2];
			int butt;
			t[0] = *b;
			t[1] = '\0';
			if (sscanf(t, "%d", &butt) == 1) {
				mask = 1<<(butt-1);
				pointer_event(mask, x, y, client);
				mask = 0;
				pointer_event(mask, x, y, client);
			}
			b++;
		}	
		return;
	}

	if (pipeinput_int == PIPEINPUT_VID) {
		v4l_key_command(down, keysym, client);
	} else if (pipeinput_int == PIPEINPUT_CONSOLE) {
		console_key_command(down, keysym, client);
	} else if (pipeinput_int == PIPEINPUT_UINPUT) {
		uinput_key_command(down, keysym, client);
	} else if (pipeinput_int == PIPEINPUT_MACOSX) {
		macosx_key_command(down, keysym, client);
	} else if (pipeinput_int == PIPEINPUT_VNC) {
		vnc_reflect_send_key((uint32_t) keysym, down);
	}
	if (pipeinput_fh == NULL) {
		return;
	}

	if (! view_only) {
		get_allowed_input(client, &input);
		if (input.keystroke) {
			can_input = 1;	/* XXX distinguish later */
		}
	}
	if (cd) {
		uid = cd->uid;
	}
	if (! can_input) {
		uid = -uid;
	}

	X_LOCK;
	name = XKeysymToString(keysym);
	X_UNLOCK;

	fprintf(pipeinput_fh, "Keysym %d %d %u %s %s\n", uid, down,
	    keysym, name ? name : "null", down ? "KeyPress" : "KeyRelease");

	fflush(pipeinput_fh);
	check_pipeinput();
}

typedef struct keyevent {
	rfbKeySym sym;
	rfbBool down;
	double time;
} keyevent_t;

#define KEY_HIST 256
static int key_history_idx = -1;
static keyevent_t key_history[KEY_HIST];

double typing_rate(double time_window, int *repeating) {
	double dt = 1.0, now = dnow();
	KeySym key = NoSymbol;
	int i, idx, cnt = 0, repeat_keys = 0;

	if (key_history_idx == -1) {
		if (repeating) {
			*repeating = 0;
		}
		return 0.0;
	}
	if (time_window > 0.0) {
		dt = time_window;
	}
	for (i=0; i<KEY_HIST; i++) {
		idx = key_history_idx - i;
		if (idx < 0) {
			idx += KEY_HIST;
		}
		if (! key_history[idx].down) {
			continue;
		}
		if (now > key_history[idx].time + dt) {
			break;
		}
		cnt++;
		if (key == NoSymbol) {
			key = key_history[idx].sym;
			repeat_keys = 1;
		} else if (key == key_history[idx].sym) {
			repeat_keys++;
		}
	}

	if (repeating) {
		if (repeat_keys >= 2) {
			*repeating = repeat_keys;
		} else {
			*repeating = 0;
		}
	}

	/*
	 * n.b. keyrate could seem very high with libvncserver buffering them
	 * so avoid using small dt.
	 */
	return ((double) cnt)/dt;
}

int skip_cr_when_scaling(char *mode) {
	int got = 0;
	
	if (!scaling) {
		return 0;
	}

	if (scaling_copyrect != scaling_copyrect0) {
		/* user override via -scale: */
		if (! scaling_copyrect) {
			return 1;
		} else {
			return 0;
		}
	}
	if (*mode == 's') {
		got = got_scrollcopyrect;
	} else if (*mode == 'w') {
		got = got_wirecopyrect;
	}
	if (scaling_copyrect || got) {
		int lat, rate;
		int link = link_rate(&lat, &rate);
		if (link == LR_DIALUP) {
			return 1;
		} else if (rate < 25) {
			/* the fill-in of the repair may be too slow */
			return 1;
		} else {
			return 0;
		}
	} else {
		return 1;
	}
}

/*
 * Physical keys.  noVNC sends each PC key press as a QEMU extended key
 * event (pseudo-encoding -258), the keysym together with the key's XT
 * ("qnum") code, once the server has confirmed the event.  With
 * -physical_keys chords or always, x11vnc confirms it and presses the
 * physical key for a shortcut, so Ctrl+C is Ctrl+C whatever language the
 * client's keyboard is set to.  Unset or off is stock: the event is never
 * confirmed.  Each option falls back to an environment variable, see
 * physkeys_option().
 *
 * With always, typing goes by the physical key too: in group 1 when that
 * gives the character under the live Shift and Lock state, else with the
 * character put into group 2 of that key alone (physkeys_fill()) and the
 * group locked to 2 for that one press.  A character found in group 1 of
 * some key of the starting keymap goes by keysym instead, so that it is
 * never in two places.
 *
 * Only keys that are safe are pressed physically: group 1 is non-empty in
 * the starting keymap (-physical_keys_snapshot, an "xmodmap -pke"
 * snapshot, or the live keymap at startup), it is unchanged since, and
 * add_keysym() has not taken the key.  Modifiers always go by keysym.
 * Everything else, and every key event without a physical key, goes the
 * stock way, in group 1: while physical keys are on, every key event x11vnc
 * sends for a client locks the group it needs, inside a server grab, and
 * leaves group 1 locked (physkeys_lock_press()).
 */
int physkeys_mode = 0;	/* 0 off, 1 chords, 2 always */

/*
 * The value of an option, or when the option is not given, of its
 * environment variable (named in the option's help text).
 */
static char *physkeys_option(char *opt, char *var) {
	return opt ? opt : getenv(var);
}

/* how a client's key press went, so its release goes the same way */
#define PK_KEYSYM	0	/* by keysym, as stock */
#define PK_GROUP1	1	/* the physical key in group 1 */
#define PK_US_LETTER	2	/* the US key of the ASCII letter sent */
#define PK_GROUP2	3	/* the physical key, its character in group 2 */

/*
 * per client, by XT code: the keys this client holds and the way each
 * went down, so its repeats and its release go the same way, and so they
 * are released when the client goes or x11vnc exits
 */
struct physkeys_client {
	struct physkeys_client *next;
	rfbClientPtr cl;
	unsigned char held[256];
	unsigned char path[256];
	KeyCode kc[256];
	unsigned char group[256];
	rfbKeySym sym[256];
};

#if !NO_X11 && HAVE_XKEYBOARD && !SKIP_XKB
#define PHYSKEYS 1

/*
 * Set while physkeys_key() calls keyboard(), so a physical press passes
 * the same gates and bookkeeping as any key; keyboard() presses kc instead
 * of looking the keysym up, and clears active.
 */
static struct {
	int active;
	KeyCode kc;
	int group;
} physkeys_override;

/*
 * XT ("qnum") code -> evdev X keycode, 0 for none.  Generated from
 * keycodemapdb (https://gitlab.com/keycodemap/keycodemapdb) commit
 * 54788039c0b3486a8883090d6736c2500177af29, the data noVNC's own table
 * comes from, with
 *   tools/keymap-gen code-map --lang=stdc data/keymaps.csv qnum xorgevdev
 * (Database checksum sha256(527727ef96d7103a8d7725a6ed9738812660b5a3f4aec086dd7b587b1ba9fcca)),
 * renamed and sized 256.
 */
static const unsigned short physkeys_qnum_to_evdev[256] = {
  [0x1] = 0x9, /* qnum:1 -> linux:1 (KEY_ESC) -> xorgevdev:9 */
  [0x2] = 0xa, /* qnum:2 -> linux:2 (KEY_1) -> xorgevdev:10 */
  [0x3] = 0xb, /* qnum:3 -> linux:3 (KEY_2) -> xorgevdev:11 */
  [0x4] = 0xc, /* qnum:4 -> linux:4 (KEY_3) -> xorgevdev:12 */
  [0x5] = 0xd, /* qnum:5 -> linux:5 (KEY_4) -> xorgevdev:13 */
  [0x6] = 0xe, /* qnum:6 -> linux:6 (KEY_5) -> xorgevdev:14 */
  [0x7] = 0xf, /* qnum:7 -> linux:7 (KEY_6) -> xorgevdev:15 */
  [0x8] = 0x10, /* qnum:8 -> linux:8 (KEY_7) -> xorgevdev:16 */
  [0x9] = 0x11, /* qnum:9 -> linux:9 (KEY_8) -> xorgevdev:17 */
  [0xa] = 0x12, /* qnum:10 -> linux:10 (KEY_9) -> xorgevdev:18 */
  [0xb] = 0x13, /* qnum:11 -> linux:11 (KEY_0) -> xorgevdev:19 */
  [0xc] = 0x14, /* qnum:12 -> linux:12 (KEY_MINUS) -> xorgevdev:20 */
  [0xd] = 0x15, /* qnum:13 -> linux:13 (KEY_EQUAL) -> xorgevdev:21 */
  [0xe] = 0x16, /* qnum:14 -> linux:14 (KEY_BACKSPACE) -> xorgevdev:22 */
  [0xf] = 0x17, /* qnum:15 -> linux:15 (KEY_TAB) -> xorgevdev:23 */
  [0x10] = 0x18, /* qnum:16 -> linux:16 (KEY_Q) -> xorgevdev:24 */
  [0x11] = 0x19, /* qnum:17 -> linux:17 (KEY_W) -> xorgevdev:25 */
  [0x12] = 0x1a, /* qnum:18 -> linux:18 (KEY_E) -> xorgevdev:26 */
  [0x13] = 0x1b, /* qnum:19 -> linux:19 (KEY_R) -> xorgevdev:27 */
  [0x14] = 0x1c, /* qnum:20 -> linux:20 (KEY_T) -> xorgevdev:28 */
  [0x15] = 0x1d, /* qnum:21 -> linux:21 (KEY_Y) -> xorgevdev:29 */
  [0x16] = 0x1e, /* qnum:22 -> linux:22 (KEY_U) -> xorgevdev:30 */
  [0x17] = 0x1f, /* qnum:23 -> linux:23 (KEY_I) -> xorgevdev:31 */
  [0x18] = 0x20, /* qnum:24 -> linux:24 (KEY_O) -> xorgevdev:32 */
  [0x19] = 0x21, /* qnum:25 -> linux:25 (KEY_P) -> xorgevdev:33 */
  [0x1a] = 0x22, /* qnum:26 -> linux:26 (KEY_LEFTBRACE) -> xorgevdev:34 */
  [0x1b] = 0x23, /* qnum:27 -> linux:27 (KEY_RIGHTBRACE) -> xorgevdev:35 */
  [0x1c] = 0x24, /* qnum:28 -> linux:28 (KEY_ENTER) -> xorgevdev:36 */
  [0x1d] = 0x25, /* qnum:29 -> linux:29 (KEY_LEFTCTRL) -> xorgevdev:37 */
  [0x1e] = 0x26, /* qnum:30 -> linux:30 (KEY_A) -> xorgevdev:38 */
  [0x1f] = 0x27, /* qnum:31 -> linux:31 (KEY_S) -> xorgevdev:39 */
  [0x20] = 0x28, /* qnum:32 -> linux:32 (KEY_D) -> xorgevdev:40 */
  [0x21] = 0x29, /* qnum:33 -> linux:33 (KEY_F) -> xorgevdev:41 */
  [0x22] = 0x2a, /* qnum:34 -> linux:34 (KEY_G) -> xorgevdev:42 */
  [0x23] = 0x2b, /* qnum:35 -> linux:35 (KEY_H) -> xorgevdev:43 */
  [0x24] = 0x2c, /* qnum:36 -> linux:36 (KEY_J) -> xorgevdev:44 */
  [0x25] = 0x2d, /* qnum:37 -> linux:37 (KEY_K) -> xorgevdev:45 */
  [0x26] = 0x2e, /* qnum:38 -> linux:38 (KEY_L) -> xorgevdev:46 */
  [0x27] = 0x2f, /* qnum:39 -> linux:39 (KEY_SEMICOLON) -> xorgevdev:47 */
  [0x28] = 0x30, /* qnum:40 -> linux:40 (KEY_APOSTROPHE) -> xorgevdev:48 */
  [0x29] = 0x31, /* qnum:41 -> linux:41 (KEY_GRAVE) -> xorgevdev:49 */
  [0x2a] = 0x32, /* qnum:42 -> linux:42 (KEY_LEFTSHIFT) -> xorgevdev:50 */
  [0x2b] = 0x33, /* qnum:43 -> linux:43 (KEY_BACKSLASH) -> xorgevdev:51 */
  [0x2c] = 0x34, /* qnum:44 -> linux:44 (KEY_Z) -> xorgevdev:52 */
  [0x2d] = 0x35, /* qnum:45 -> linux:45 (KEY_X) -> xorgevdev:53 */
  [0x2e] = 0x36, /* qnum:46 -> linux:46 (KEY_C) -> xorgevdev:54 */
  [0x2f] = 0x37, /* qnum:47 -> linux:47 (KEY_V) -> xorgevdev:55 */
  [0x30] = 0x38, /* qnum:48 -> linux:48 (KEY_B) -> xorgevdev:56 */
  [0x31] = 0x39, /* qnum:49 -> linux:49 (KEY_N) -> xorgevdev:57 */
  [0x32] = 0x3a, /* qnum:50 -> linux:50 (KEY_M) -> xorgevdev:58 */
  [0x33] = 0x3b, /* qnum:51 -> linux:51 (KEY_COMMA) -> xorgevdev:59 */
  [0x34] = 0x3c, /* qnum:52 -> linux:52 (KEY_DOT) -> xorgevdev:60 */
  [0x35] = 0x3d, /* qnum:53 -> linux:53 (KEY_SLASH) -> xorgevdev:61 */
  [0x36] = 0x3e, /* qnum:54 -> linux:54 (KEY_RIGHTSHIFT) -> xorgevdev:62 */
  [0x37] = 0x3f, /* qnum:55 -> linux:55 (KEY_KPASTERISK) -> xorgevdev:63 */
  [0x38] = 0x40, /* qnum:56 -> linux:56 (KEY_LEFTALT) -> xorgevdev:64 */
  [0x39] = 0x41, /* qnum:57 -> linux:57 (KEY_SPACE) -> xorgevdev:65 */
  [0x3a] = 0x42, /* qnum:58 -> linux:58 (KEY_CAPSLOCK) -> xorgevdev:66 */
  [0x3b] = 0x43, /* qnum:59 -> linux:59 (KEY_F1) -> xorgevdev:67 */
  [0x3c] = 0x44, /* qnum:60 -> linux:60 (KEY_F2) -> xorgevdev:68 */
  [0x3d] = 0x45, /* qnum:61 -> linux:61 (KEY_F3) -> xorgevdev:69 */
  [0x3e] = 0x46, /* qnum:62 -> linux:62 (KEY_F4) -> xorgevdev:70 */
  [0x3f] = 0x47, /* qnum:63 -> linux:63 (KEY_F5) -> xorgevdev:71 */
  [0x40] = 0x48, /* qnum:64 -> linux:64 (KEY_F6) -> xorgevdev:72 */
  [0x41] = 0x49, /* qnum:65 -> linux:65 (KEY_F7) -> xorgevdev:73 */
  [0x42] = 0x4a, /* qnum:66 -> linux:66 (KEY_F8) -> xorgevdev:74 */
  [0x43] = 0x4b, /* qnum:67 -> linux:67 (KEY_F9) -> xorgevdev:75 */
  [0x44] = 0x4c, /* qnum:68 -> linux:68 (KEY_F10) -> xorgevdev:76 */
  [0x45] = 0x4d, /* qnum:69 -> linux:69 (KEY_NUMLOCK) -> xorgevdev:77 */
  [0x46] = 0x4e, /* qnum:70 -> linux:70 (KEY_SCROLLLOCK) -> xorgevdev:78 */
  [0x47] = 0x4f, /* qnum:71 -> linux:71 (KEY_KP7) -> xorgevdev:79 */
  [0x48] = 0x50, /* qnum:72 -> linux:72 (KEY_KP8) -> xorgevdev:80 */
  [0x49] = 0x51, /* qnum:73 -> linux:73 (KEY_KP9) -> xorgevdev:81 */
  [0x4a] = 0x52, /* qnum:74 -> linux:74 (KEY_KPMINUS) -> xorgevdev:82 */
  [0x4b] = 0x53, /* qnum:75 -> linux:75 (KEY_KP4) -> xorgevdev:83 */
  [0x4c] = 0x54, /* qnum:76 -> linux:76 (KEY_KP5) -> xorgevdev:84 */
  [0x4d] = 0x55, /* qnum:77 -> linux:77 (KEY_KP6) -> xorgevdev:85 */
  [0x4e] = 0x56, /* qnum:78 -> linux:78 (KEY_KPPLUS) -> xorgevdev:86 */
  [0x4f] = 0x57, /* qnum:79 -> linux:79 (KEY_KP1) -> xorgevdev:87 */
  [0x50] = 0x58, /* qnum:80 -> linux:80 (KEY_KP2) -> xorgevdev:88 */
  [0x51] = 0x59, /* qnum:81 -> linux:81 (KEY_KP3) -> xorgevdev:89 */
  [0x52] = 0x5a, /* qnum:82 -> linux:82 (KEY_KP0) -> xorgevdev:90 */
  [0x53] = 0x5b, /* qnum:83 -> linux:83 (KEY_KPDOT) -> xorgevdev:91 */
  [0x54] = 0x6b, /* qnum:84 -> linux:99 (KEY_SYSRQ) -> xorgevdev:107 */
  [0x55] = 0xc2, /* qnum:85 -> linux:186 (KEY_F16) -> xorgevdev:194 */
  [0x56] = 0x5e, /* qnum:86 -> linux:86 (KEY_102ND) -> xorgevdev:94 */
  [0x57] = 0x5f, /* qnum:87 -> linux:87 (KEY_F11) -> xorgevdev:95 */
  [0x58] = 0x60, /* qnum:88 -> linux:88 (KEY_F12) -> xorgevdev:96 */
  [0x59] = 0x7d, /* qnum:89 -> linux:117 (KEY_KPEQUAL) -> xorgevdev:125 */
  [0x5a] = 0xc6, /* qnum:90 -> linux:190 (KEY_F20) -> xorgevdev:198 */
  [0x5b] = 0x6d, /* qnum:91 -> linux:101 (KEY_LINEFEED) -> xorgevdev:109 */
  [0x5c] = 0x67, /* qnum:92 -> linux:95 (KEY_KPJPCOMMA) -> xorgevdev:103 */
  [0x5d] = 0xbf, /* qnum:93 -> linux:183 (KEY_F13) -> xorgevdev:191 */
  [0x5e] = 0xc0, /* qnum:94 -> linux:184 (KEY_F14) -> xorgevdev:192 */
  [0x5f] = 0xc1, /* qnum:95 -> linux:185 (KEY_F15) -> xorgevdev:193 */
  [0x63] = 0xb1, /* qnum:99 -> linux:169 (KEY_PHONE) -> xorgevdev:177 */
  [0x64] = 0x8e, /* qnum:100 -> linux:134 (KEY_OPEN) -> xorgevdev:142 */
  [0x65] = 0x8f, /* qnum:101 -> linux:135 (KEY_PASTE) -> xorgevdev:143 */
  [0x66] = 0x95, /* qnum:102 -> linux:141 (KEY_SETUP) -> xorgevdev:149 */
  [0x67] = 0x98, /* qnum:103 -> linux:144 (KEY_FILE) -> xorgevdev:152 */
  [0x68] = 0x99, /* qnum:104 -> linux:145 (KEY_SENDFILE) -> xorgevdev:153 */
  [0x69] = 0x9a, /* qnum:105 -> linux:146 (KEY_DELETEFILE) -> xorgevdev:154 */
  [0x6a] = 0x9f, /* qnum:106 -> linux:151 (KEY_MSDOS) -> xorgevdev:159 */
  [0x6b] = 0xa1, /* qnum:107 -> linux:153 (KEY_DIRECTION) -> xorgevdev:161 */
  [0x6c] = 0xa9, /* qnum:108 -> linux:161 (KEY_EJECTCD) -> xorgevdev:169 */
  [0x6d] = 0xc9, /* qnum:109 -> linux:193 (KEY_F23) -> xorgevdev:201 */
  [0x6f] = 0xca, /* qnum:111 -> linux:194 (KEY_F24) -> xorgevdev:202 */
  [0x70] = 0x65, /* qnum:112 -> linux:93 (KEY_KATAKANAHIRAGANA) -> xorgevdev:101 */
  [0x71] = 0x83, /* qnum:113 -> linux:123 (KEY_HANJA) -> xorgevdev:131 */
  [0x72] = 0x82, /* qnum:114 -> linux:122 (KEY_HANGEUL) -> xorgevdev:130 */
  [0x73] = 0x61, /* qnum:115 -> linux:89 (KEY_RO) -> xorgevdev:97 */
  [0x74] = 0xc7, /* qnum:116 -> linux:191 (KEY_F21) -> xorgevdev:199 */
  [0x75] = 0xb9, /* qnum:117 -> linux:177 (KEY_SCROLLUP) -> xorgevdev:185 */
  [0x76] = 0x5d, /* qnum:118 -> linux:85 (KEY_ZENKAKUHANKAKU) -> xorgevdev:93 */
  [0x77] = 0x63, /* qnum:119 -> linux:91 (KEY_HIRAGANA) -> xorgevdev:99 */
  [0x78] = 0x62, /* qnum:120 -> linux:90 (KEY_KATAKANA) -> xorgevdev:98 */
  [0x79] = 0x64, /* qnum:121 -> linux:92 (KEY_HENKAN) -> xorgevdev:100 */
  [0x7b] = 0x66, /* qnum:123 -> linux:94 (KEY_MUHENKAN) -> xorgevdev:102 */
  [0x7d] = 0x84, /* qnum:125 -> linux:124 (KEY_YEN) -> xorgevdev:132 */
  [0x7e] = 0x81, /* qnum:126 -> linux:121 (KEY_KPCOMMA) -> xorgevdev:129 */
  [0x81] = 0xb3, /* qnum:129 -> linux:171 (KEY_CONFIG) -> xorgevdev:179 */
  [0x82] = 0x9e, /* qnum:130 -> linux:150 (KEY_WWW) -> xorgevdev:158 */
  [0x83] = 0xc3, /* qnum:131 -> linux:187 (KEY_F17) -> xorgevdev:195 */
  [0x84] = 0xc5, /* qnum:132 -> linux:189 (KEY_F19) -> xorgevdev:197 */
  [0x85] = 0x89, /* qnum:133 -> linux:129 (KEY_AGAIN) -> xorgevdev:137 */
  [0x86] = 0x8a, /* qnum:134 -> linux:130 (KEY_PROPS) -> xorgevdev:138 */
  [0x87] = 0x8b, /* qnum:135 -> linux:131 (KEY_UNDO) -> xorgevdev:139 */
  [0x88] = 0xb8, /* qnum:136 -> linux:176 (KEY_EDIT) -> xorgevdev:184 */
  [0x89] = 0xbd, /* qnum:137 -> linux:181 (KEY_NEW) -> xorgevdev:189 */
  [0x8a] = 0xbe, /* qnum:138 -> linux:182 (KEY_REDO) -> xorgevdev:190 */
  [0x8b] = 0x80, /* qnum:139 -> linux:120 (KEY_SCALE) -> xorgevdev:128 */
  [0x8c] = 0x8c, /* qnum:140 -> linux:132 (KEY_FRONT) -> xorgevdev:140 */
  [0x8e] = 0xf1, /* qnum:142 -> linux:233 (KEY_FORWARDMAIL) -> xorgevdev:241 */
  [0x8f] = 0xba, /* qnum:143 -> linux:178 (KEY_SCROLLDOWN) -> xorgevdev:186 */
  [0x90] = 0xad, /* qnum:144 -> linux:165 (KEY_PREVIOUSSONG) -> xorgevdev:173 */
  [0x92] = 0xa0, /* qnum:146 -> linux:152 (KEY_SCREENLOCK) -> xorgevdev:160 */
  [0x93] = 0x9b, /* qnum:147 -> linux:147 (KEY_XFER) -> xorgevdev:155 */
  [0x94] = 0xe6, /* qnum:148 -> linux:222 (KEY_ALTERASE) -> xorgevdev:230 */
  [0x95] = 0xcb, /* qnum:149 -> linux:195 (unnamed) -> xorgevdev:203 */
  [0x96] = 0xcc, /* qnum:150 -> linux:196 (unnamed) -> xorgevdev:204 */
  [0x97] = 0x9d, /* qnum:151 -> linux:149 (KEY_PROG2) -> xorgevdev:157 */
  [0x98] = 0xb0, /* qnum:152 -> linux:168 (KEY_REWIND) -> xorgevdev:176 */
  [0x99] = 0xab, /* qnum:153 -> linux:163 (KEY_NEXTSONG) -> xorgevdev:171 */
  [0x9a] = 0xcd, /* qnum:154 -> linux:197 (unnamed) -> xorgevdev:205 */
  [0x9b] = 0xce, /* qnum:155 -> linux:198 (unnamed) -> xorgevdev:206 */
  [0x9c] = 0x68, /* qnum:156 -> linux:96 (KEY_KPENTER) -> xorgevdev:104 */
  [0x9d] = 0x69, /* qnum:157 -> linux:97 (KEY_RIGHTCTRL) -> xorgevdev:105 */
  [0x9e] = 0x93, /* qnum:158 -> linux:139 (KEY_MENU) -> xorgevdev:147 */
  [0x9f] = 0x9c, /* qnum:159 -> linux:148 (KEY_PROG1) -> xorgevdev:156 */
  [0xa0] = 0x79, /* qnum:160 -> linux:113 (KEY_MUTE) -> xorgevdev:121 */
  [0xa1] = 0x94, /* qnum:161 -> linux:140 (KEY_CALC) -> xorgevdev:148 */
  [0xa2] = 0xac, /* qnum:162 -> linux:164 (KEY_PLAYPAUSE) -> xorgevdev:172 */
  [0xa3] = 0xa8, /* qnum:163 -> linux:160 (KEY_CLOSECD) -> xorgevdev:168 */
  [0xa4] = 0xae, /* qnum:164 -> linux:166 (KEY_STOPCD) -> xorgevdev:174 */
  [0xa5] = 0xd5, /* qnum:165 -> linux:205 (KEY_SUSPEND) -> xorgevdev:213 */
  [0xa6] = 0xa2, /* qnum:166 -> linux:154 (KEY_CYCLEWINDOWS) -> xorgevdev:162 */
  [0xa7] = 0xcf, /* qnum:167 -> linux:199 (unnamed) -> xorgevdev:207 */
  [0xa8] = 0xd0, /* qnum:168 -> linux:200 (KEY_PLAYCD) -> xorgevdev:208 */
  [0xa9] = 0xd1, /* qnum:169 -> linux:201 (KEY_PAUSECD) -> xorgevdev:209 */
  [0xab] = 0xd2, /* qnum:171 -> linux:202 (KEY_PROG3) -> xorgevdev:210 */
  [0xac] = 0xd3, /* qnum:172 -> linux:203 (KEY_PROG4) -> xorgevdev:211 */
  [0xad] = 0xd4, /* qnum:173 -> linux:204 (KEY_DASHBOARD) -> xorgevdev:212 */
  [0xae] = 0x7a, /* qnum:174 -> linux:114 (KEY_VOLUMEDOWN) -> xorgevdev:122 */
  [0xaf] = 0xd6, /* qnum:175 -> linux:206 (KEY_CLOSE) -> xorgevdev:214 */
  [0xb0] = 0x7b, /* qnum:176 -> linux:115 (KEY_VOLUMEUP) -> xorgevdev:123 */
  [0xb1] = 0xaf, /* qnum:177 -> linux:167 (KEY_RECORD) -> xorgevdev:175 */
  [0xb2] = 0xb4, /* qnum:178 -> linux:172 (KEY_HOMEPAGE) -> xorgevdev:180 */
  [0xb3] = 0xd7, /* qnum:179 -> linux:207 (KEY_PLAY) -> xorgevdev:215 */
  [0xb4] = 0xd8, /* qnum:180 -> linux:208 (KEY_FASTFORWARD) -> xorgevdev:216 */
  [0xb5] = 0x6a, /* qnum:181 -> linux:98 (KEY_KPSLASH) -> xorgevdev:106 */
  [0xb6] = 0xd9, /* qnum:182 -> linux:209 (KEY_BASSBOOST) -> xorgevdev:217 */
  [0xb7] = 0x6b, /* qnum:183 -> linux:99 (KEY_SYSRQ) -> xorgevdev:107 */
  [0xb8] = 0x6c, /* qnum:184 -> linux:100 (KEY_RIGHTALT) -> xorgevdev:108 */
  [0xb9] = 0xda, /* qnum:185 -> linux:210 (KEY_PRINT) -> xorgevdev:218 */
  [0xba] = 0xdb, /* qnum:186 -> linux:211 (KEY_HP) -> xorgevdev:219 */
  [0xbb] = 0xdc, /* qnum:187 -> linux:212 (KEY_CAMERA) -> xorgevdev:220 */
  [0xbc] = 0x91, /* qnum:188 -> linux:137 (KEY_CUT) -> xorgevdev:145 */
  [0xbd] = 0xdd, /* qnum:189 -> linux:213 (KEY_SOUND) -> xorgevdev:221 */
  [0xbe] = 0xde, /* qnum:190 -> linux:214 (KEY_QUESTION) -> xorgevdev:222 */
  [0xbf] = 0xdf, /* qnum:191 -> linux:215 (KEY_EMAIL) -> xorgevdev:223 */
  [0xc0] = 0xe0, /* qnum:192 -> linux:216 (KEY_CHAT) -> xorgevdev:224 */
  [0xc1] = 0x90, /* qnum:193 -> linux:136 (KEY_FIND) -> xorgevdev:144 */
  [0xc2] = 0xe2, /* qnum:194 -> linux:218 (KEY_CONNECT) -> xorgevdev:226 */
  [0xc3] = 0xe3, /* qnum:195 -> linux:219 (KEY_FINANCE) -> xorgevdev:227 */
  [0xc4] = 0xe4, /* qnum:196 -> linux:220 (KEY_SPORT) -> xorgevdev:228 */
  [0xc5] = 0xe5, /* qnum:197 -> linux:221 (KEY_SHOP) -> xorgevdev:229 */
  [0xc6] = 0x7f, /* qnum:198 -> linux:119 (KEY_PAUSE) -> xorgevdev:127 */
  [0xc7] = 0x6e, /* qnum:199 -> linux:102 (KEY_HOME) -> xorgevdev:110 */
  [0xc8] = 0x6f, /* qnum:200 -> linux:103 (KEY_UP) -> xorgevdev:111 */
  [0xc9] = 0x70, /* qnum:201 -> linux:104 (KEY_PAGEUP) -> xorgevdev:112 */
  [0xca] = 0xe7, /* qnum:202 -> linux:223 (KEY_CANCEL) -> xorgevdev:231 */
  [0xcb] = 0x71, /* qnum:203 -> linux:105 (KEY_LEFT) -> xorgevdev:113 */
  [0xcc] = 0xe8, /* qnum:204 -> linux:224 (KEY_BRIGHTNESSDOWN) -> xorgevdev:232 */
  [0xcd] = 0x72, /* qnum:205 -> linux:106 (KEY_RIGHT) -> xorgevdev:114 */
  [0xce] = 0x7e, /* qnum:206 -> linux:118 (KEY_KPPLUSMINUS) -> xorgevdev:126 */
  [0xcf] = 0x73, /* qnum:207 -> linux:107 (KEY_END) -> xorgevdev:115 */
  [0xd0] = 0x74, /* qnum:208 -> linux:108 (KEY_DOWN) -> xorgevdev:116 */
  [0xd1] = 0x75, /* qnum:209 -> linux:109 (KEY_PAGEDOWN) -> xorgevdev:117 */
  [0xd2] = 0x76, /* qnum:210 -> linux:110 (KEY_INSERT) -> xorgevdev:118 */
  [0xd3] = 0x77, /* qnum:211 -> linux:111 (KEY_DELETE) -> xorgevdev:119 */
  [0xd4] = 0xe9, /* qnum:212 -> linux:225 (KEY_BRIGHTNESSUP) -> xorgevdev:233 */
  [0xd5] = 0xf2, /* qnum:213 -> linux:234 (KEY_SAVE) -> xorgevdev:242 */
  [0xd6] = 0xeb, /* qnum:214 -> linux:227 (KEY_SWITCHVIDEOMODE) -> xorgevdev:235 */
  [0xd7] = 0xec, /* qnum:215 -> linux:228 (KEY_KBDILLUMTOGGLE) -> xorgevdev:236 */
  [0xd8] = 0xed, /* qnum:216 -> linux:229 (KEY_KBDILLUMDOWN) -> xorgevdev:237 */
  [0xd9] = 0xee, /* qnum:217 -> linux:230 (KEY_KBDILLUMUP) -> xorgevdev:238 */
  [0xda] = 0xef, /* qnum:218 -> linux:231 (KEY_SEND) -> xorgevdev:239 */
  [0xdb] = 0x85, /* qnum:219 -> linux:125 (KEY_LEFTMETA) -> xorgevdev:133 */
  [0xdc] = 0x86, /* qnum:220 -> linux:126 (KEY_RIGHTMETA) -> xorgevdev:134 */
  [0xdd] = 0x87, /* qnum:221 -> linux:127 (KEY_COMPOSE) -> xorgevdev:135 */
  [0xde] = 0x7c, /* qnum:222 -> linux:116 (KEY_POWER) -> xorgevdev:124 */
  [0xdf] = 0x96, /* qnum:223 -> linux:142 (KEY_SLEEP) -> xorgevdev:150 */
  [0xe3] = 0x97, /* qnum:227 -> linux:143 (KEY_WAKEUP) -> xorgevdev:151 */
  [0xe4] = 0xf0, /* qnum:228 -> linux:232 (KEY_REPLY) -> xorgevdev:240 */
  [0xe5] = 0xe1, /* qnum:229 -> linux:217 (KEY_SEARCH) -> xorgevdev:225 */
  [0xe6] = 0xa4, /* qnum:230 -> linux:156 (KEY_BOOKMARKS) -> xorgevdev:164 */
  [0xe7] = 0xb5, /* qnum:231 -> linux:173 (KEY_REFRESH) -> xorgevdev:181 */
  [0xe8] = 0x88, /* qnum:232 -> linux:128 (KEY_STOP) -> xorgevdev:136 */
  [0xe9] = 0xa7, /* qnum:233 -> linux:159 (KEY_FORWARD) -> xorgevdev:167 */
  [0xea] = 0xa6, /* qnum:234 -> linux:158 (KEY_BACK) -> xorgevdev:166 */
  [0xeb] = 0xa5, /* qnum:235 -> linux:157 (KEY_COMPUTER) -> xorgevdev:165 */
  [0xec] = 0xa3, /* qnum:236 -> linux:155 (KEY_MAIL) -> xorgevdev:163 */
  [0xed] = 0xea, /* qnum:237 -> linux:226 (KEY_MEDIA) -> xorgevdev:234 */
  [0xef] = 0x78, /* qnum:239 -> linux:112 (KEY_MACRO) -> xorgevdev:120 */
  [0xf0] = 0xf3, /* qnum:240 -> linux:235 (KEY_DOCUMENTS) -> xorgevdev:243 */
  [0xf1] = 0xf4, /* qnum:241 -> linux:236 (KEY_BATTERY) -> xorgevdev:244 */
  [0xf2] = 0xf5, /* qnum:242 -> linux:237 (KEY_BLUETOOTH) -> xorgevdev:245 */
  [0xf3] = 0xf6, /* qnum:243 -> linux:238 (KEY_WLAN) -> xorgevdev:246 */
  [0xf4] = 0xf7, /* qnum:244 -> linux:239 (KEY_UWB) -> xorgevdev:247 */
  [0xf5] = 0x92, /* qnum:245 -> linux:138 (KEY_HELP) -> xorgevdev:146 */
  [0xf6] = 0xbb, /* qnum:246 -> linux:179 (KEY_KPLEFTPAREN) -> xorgevdev:187 */
  [0xf7] = 0xc4, /* qnum:247 -> linux:188 (KEY_F18) -> xorgevdev:196 */
  [0xf8] = 0x8d, /* qnum:248 -> linux:133 (KEY_COPY) -> xorgevdev:141 */
  [0xf9] = 0xc8, /* qnum:249 -> linux:192 (KEY_F22) -> xorgevdev:200 */
  [0xfb] = 0xbc, /* qnum:251 -> linux:180 (KEY_KPRIGHTPAREN) -> xorgevdev:188 */
  [0xfd] = 0xaa, /* qnum:253 -> linux:162 (KEY_EJECTCLOSECD) -> xorgevdev:170 */
};

/* group 1, levels 1 and 2, of each key in the starting keymap */
static KeySym physkeys_snap[0x100][2];
/* the key of each lower case ASCII letter in the starting keymap */
static KeyCode physkeys_us_letter[26];
/* the server's key types and syms, fetched for each typing press */
static XkbDescPtr physkeys_xkb = NULL;
/* -keymap_lock, the flock shared with whoever else maps keys */
static int physkeys_lock_fd = -1;
/* the client's keyboard device, for physkeys_lock_press() */
static int physkeys_dev_id = -1;
/* the press records of the clients that use the event */
static struct physkeys_client *physkeys_clients = NULL;
/* the record was read at startup, see physkeys_register() */
static int physkeys_record_read = 0;

static int physkeys_usable(void) {
	/*
	 * the paths without -xkb use the core map; one client thread at a
	 * time; -multiptr types on each client's own keyboard device, whose
	 * group physkeys_lock_press() does not lock
	 */
	return physkeys_mode && dpy && ! raw_fb && xkb_present
	    && use_xkb_modtweak && use_modifier_tweak && ! use_threads
	    && ! use_multipointer;
}

static KeySym physkeys_keysym(const char *name) {
	if (! strcmp(name, "NoSymbol")) {
		return NoSymbol;
	}
	return XStringToKeysym(name);
}

/* read an "xmodmap -pke" snapshot, the number of keycode lines it had */
static int physkeys_snapshot_file(const char *path) {
	FILE *in;
	char line[1024], s1[256], s2[256];
	int kc, got, n = 0;

	if (! path || ! *path || (in = fopen(path, "r")) == NULL) {
		return 0;
	}
	while (fgets(line, sizeof(line), in)) {
		got = sscanf(line, " keycode %d = %255s %255s", &kc, s1, s2);
		if (got < 1 || kc < 0 || kc >= 0x100) {
			continue;
		}
		physkeys_snap[kc][0] = got >= 2 ? physkeys_keysym(s1) : NoSymbol;
		physkeys_snap[kc][1] = got >= 3 ? physkeys_keysym(s2) : NoSymbol;
		n++;
	}
	fclose(in);
	return n;
}

/* the live keymap instead, call with the X lock held */
static void physkeys_snapshot_live(void) {
	int minkey, maxkey, per, kc;
	KeySym *map;

	XDisplayKeycodes(dpy, &minkey, &maxkey);
	map = XGetKeyboardMapping(dpy, minkey, maxkey - minkey + 1, &per);
	if (map == NULL) {
		return;
	}
	for (kc = minkey; kc <= maxkey && kc < 0x100; kc++) {
		physkeys_snap[kc][0] = map[(kc - minkey) * per];
		physkeys_snap[kc][1] = per > 1 ? map[(kc - minkey) * per + 1]
		    : NoSymbol;
	}
	XFree_wr(map);
}

static void physkeys_snapshot(void) {
	char *path = physkeys_option(physical_keys_snapshot,
	    "X11VNC_PHYSICAL_KEYS_SNAPSHOT");
	int kc, i;

	memset(physkeys_snap, 0, sizeof(physkeys_snap));
	if (! physkeys_snapshot_file(path)) {
		if (path && *path) {
			rfbLog("physical keys: no keymap snapshot in %s, "
			    "using the live keymap\n", path);
		}
		physkeys_snapshot_live();
	}
	for (i = 0; i < 26; i++) {
		physkeys_us_letter[i] = 0;
		for (kc = 8; kc < 0x100; kc++) {
			if (physkeys_snap[kc][0] == (KeySym) (XK_a + i)) {
				physkeys_us_letter[i] = kc;
				break;
			}
		}
	}
}

/* whether the server's keycodes are evdev, call with the X lock held */
static int physkeys_evdev(void) {
	XkbDescPtr xkb = XkbAllocKeyboard();
	int evdev = 0;

	if (xkb == NULL) {
		return 0;
	}
	if (XkbGetNames(dpy, XkbKeycodesNameMask, xkb) == Success
	    && xkb->names && xkb->names->keycodes != None) {
		char *name = XGetAtomName(dpy, xkb->names->keycodes);
		if (name) {
			evdev = ! strncmp(name, "evdev", 5);
			XFree_wr(name);
		}
	}
	XkbFreeKeyboard(xkb, 0, True);
	return evdev;
}

/* see the comment at the top, call with the X lock held */
static int physkeys_safe(KeyCode kc) {
	KeySym *syms;
	int per = 0, same;

	if (kc < 8 || (physkeys_snap[kc][0] == NoSymbol
	    && physkeys_snap[kc][1] == NoSymbol)) {
		return 0;
	}
	if (added_keysyms[kc] != NoSymbol) {
		return 0;
	}
	syms = XGetKeyboardMapping(dpy, kc, 1, &per);
	if (syms == NULL) {
		return 0;
	}
	same = per > 0 && syms[0] == physkeys_snap[kc][0]
	    && (per > 1 ? syms[1] : NoSymbol) == physkeys_snap[kc][1];
	XFree_wr(syms);
	return same;
}

/* Shift, Control, Alt, Meta, Super, Hyper, AltGr and the Locks */
static int physkeys_modifier(rfbKeySym keysym) {
	return IsModifierKey((KeySym) keysym) || keysym == XK_Scroll_Lock;
}

/* a keysym -remap changes: it goes by keysym, so keyboard() remaps it */
static int physkeys_remapped(rfbKeySym keysym) {
	keyremap_t *remap;

	for (remap = keyremaps; remap != NULL; remap = remap->next) {
		if (remap->before == (KeySym) keysym) {
			return 1;
		}
	}
	return 0;
}

/* Digit1-Digit0, KeyQ-KeyP, KeyA-KeyL and KeyZ-KeyM */
static int physkeys_letter_or_digit_key(unsigned int qnum) {
	return (qnum >= 0x02 && qnum <= 0x0b) || (qnum >= 0x10 && qnum <= 0x19)
	    || (qnum >= 0x1e && qnum <= 0x26) || (qnum >= 0x2c && qnum <= 0x32);
}

/*
 * A shortcut: the X server's live state has Control, Alt or Super, and
 * AltGr (ISO_Level3_Shift or Mode_switch) is not held.  The live state,
 * not track_mod_state(): a Ctrl released behind our back (xdotool keyup)
 * would otherwise turn later typing into shortcuts.  The live modifiers go
 * to *mods.  Call with the X lock held.
 */
static int physkeys_chord(unsigned int *mods) {
	XkbStateRec st;
	unsigned int altgr, chord;

	*mods = 0;
	if (XkbGetState(dpy, XkbUseCoreKbd, &st) != Success) {
		return 0;
	}
	*mods = st.mods;
	altgr = XkbKeysymToModifiers(dpy, XK_ISO_Level3_Shift)
	    | XkbKeysymToModifiers(dpy, XK_Mode_switch);
	chord = (ControlMask | XkbKeysymToModifiers(dpy, XK_Alt_L)
	    | XkbKeysymToModifiers(dpy, XK_Super_L)) & ~altgr;
	if ((st.base_mods | st.latched_mods) & altgr) {
		return 0;
	}
	return (st.mods & chord) != 0;
}

/*
 * XConvertCase() of Xlib, every script; the macro above it in this file
 * knows Latin 1 only.
 */
static void physkeys_case(KeySym ks, KeySym *lower, KeySym *upper) {
	(XConvertCase)(ks, lower, upper);
}

/* fetch the server's key types and syms afresh, call with the X lock held */
static int physkeys_map(void) {
	if (physkeys_xkb) {
		XkbFreeKeyboard(physkeys_xkb, 0, True);
	}
	physkeys_xkb = XkbGetMap(dpy, XkbKeyTypesMask | XkbKeySymsMask,
	    XkbUseCoreKbd);
	return physkeys_xkb != NULL;
}

/*
 * The keysym an application reads from kc in group (0 or 1) with the
 * modifiers mods, in physkeys_xkb: the level the key's type picks, upper
 * case when Lock is on and the type leaves it (as Xlib, GTK and Chrome do).
 */
static KeySym physkeys_sym(KeyCode kc, int group, unsigned int mods) {
	unsigned int used = 0;
	KeySym ks = NoSymbol, lower, upper;

	if (! physkeys_xkb || ! XkbKeycodeInRange(physkeys_xkb, kc)
	    || XkbKeyNumGroups(physkeys_xkb, kc) == 0) {
		return NoSymbol;
	}
	XkbTranslateKeyCode(physkeys_xkb, kc,
	    (mods & 0xff) | ((group & 3) << 13), &used, &ks);
	if (ks != NoSymbol && (mods & ~used & LockMask)) {
		physkeys_case(ks, &lower, &upper);
		ks = upper;
	}
	return ks;
}

/*
 * Whether group 1 of some key of the starting keymap has keysym, or the
 * Latin 1 keysym of the same character (XConvertCase() gives the Unicode
 * keysym of 'I' as the upper case of the Unicode dotless i).
 */
static int physkeys_in_layout(KeySym keysym) {
	XkbDescPtr xkb = physkeys_xkb;
	KeySym *syms, latin1 = keysym;
	int kc, lvl, width;

	if ((keysym >= 0x1000020 && keysym <= 0x100007e)
	    || (keysym >= 0x10000a0 && keysym <= 0x10000ff)) {
		latin1 = keysym & 0xff;
	}
	for (kc = xkb->min_key_code; kc <= xkb->max_key_code && kc < 0x100;
	    kc++) {
		if (physkeys_snap[kc][0] == NoSymbol
		    && physkeys_snap[kc][1] == NoSymbol) {
			continue;	/* a spare key */
		}
		if (XkbKeyNumGroups(xkb, kc) == 0) {
			continue;
		}
		syms = XkbKeySymsPtr(xkb, kc);
		width = XkbKeyGroupWidth(xkb, kc, XkbGroup1Index);
		for (lvl = 0; lvl < width; lvl++) {
			if (syms[lvl] == keysym || syms[lvl] == latin1) {
				return 1;
			}
		}
	}
	return 0;
}

/*
 * Take the -keymap_lock flock without waiting: whoever else changes the
 * keymap (a program typing with xdotool) holds it meanwhile.  1 when taken
 * or there is no lock.
 */
static int physkeys_trylock(void) {
	char *path = physkeys_option(keymap_lock_file, "X11VNC_KEYMAP_LOCK");

	if (! path || ! *path) {
		return 1;
	}
#ifdef LOCK_EX
	if (physkeys_lock_fd < 0) {
		physkeys_lock_fd = open(path, O_RDWR | O_CREAT, 0644);
		if (physkeys_lock_fd < 0) {
			rfbLogPerror("physkeys: keymap lock");
			return 0;
		}
		fcntl(physkeys_lock_fd, F_SETFD, FD_CLOEXEC);
	}
	return flock(physkeys_lock_fd, LOCK_EX | LOCK_NB) == 0;
#else
	/* asked for, but no flock(): never change the keymap (-2: logged) */
	if (physkeys_lock_fd == -1) {
		physkeys_lock_fd = -2;
		rfbLog("physical keys: no flock() here, -keymap_lock is always "
		    "busy\n");
	}
	return 0;
#endif
}

static void physkeys_unlock(void) {
#ifdef LOCK_EX
	if (physkeys_lock_fd >= 0) {
		flock(physkeys_lock_fd, LOCK_UN);
	}
#endif
}

/*
 * Write the -physical_keys_record file: one "<keycode> <keysym>" line per
 * key whose group 2 x11vnc filled, through a temporary file and a rename, so
 * a later x11vnc removes them after a crash (physkeys_cleanup_from_record).
 * A key being refilled has the keysym it replaces after it: a crash before
 * the change reaches the server leaves that one.
 */
static void physkeys_record_write(void) {
	char *path = physkeys_option(physical_keys_record,
	    "X11VNC_PHYSICAL_KEYS_RECORD"), *tmp;
	FILE *out = NULL;
	int kc, ok, fd;

	if (! path || ! *path) {
		return;
	}
	tmp = (char *) malloc(strlen(path) + 32);
	if (tmp == NULL) {
		return;
	}
	sprintf(tmp, "%s.%d", path, (int) getpid());
	/* a new file, never one a symlink planted there points to */
	unlink(tmp);
	fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL, 0644);
	if (fd >= 0 && (out = fdopen(fd, "w")) == NULL) {
		close(fd);
		unlink(tmp);
	}
	if (out == NULL) {
		rfbLogPerror("physkeys: record");
		free(tmp);
		return;
	}
	for (kc = 0; kc < 0x100; kc++) {
		if (physkeys_fill_sym[kc] == NoSymbol) {
			continue;
		}
		if (physkeys_fill_old[kc] != NoSymbol) {
			fprintf(out, "%d 0x%lx 0x%lx\n", kc,
			    (unsigned long) physkeys_fill_sym[kc],
			    (unsigned long) physkeys_fill_old[kc]);
		} else {
			fprintf(out, "%d 0x%lx\n", kc,
			    (unsigned long) physkeys_fill_sym[kc]);
		}
	}
	ok = fclose(out) == 0;
	if (! ok || rename(tmp, path) != 0) {
		rfbLogPerror("physkeys: record");
		unlink(tmp);
	}
	free(tmp);
}

/* the key type called name, with levels levels, or -1 */
static int physkeys_type(const char *name, int levels) {
	XkbClientMapPtr map = physkeys_xkb->map;
	Atom atom = XInternAtom(dpy, name, True);
	int i;

	for (i = 0; atom != None && map && i < map->num_types; i++) {
		if (map->types[i].name == atom) {
			return map->types[i].num_levels == levels ? i : -1;
		}
	}
	return -1;
}

/*
 * Whether group 2 of kc in physkeys_xkb is still x11vnc's fill: it holds
 * the recorded character (or, during a refill, the one it replaces) at
 * level 1 or 2, and the keymap has no name for group 2.  x11vnc never
 * names it; a layout with a second group of its own (setxkbmap us,il)
 * does, even where its letter is the one x11vnc put there.  Call with the
 * X lock held, after physkeys_map().
 */
static int physkeys_ours(KeyCode kc) {
	XkbDescPtr xkb = physkeys_xkb;
	KeySym *syms, fill = physkeys_fill_sym[kc], old = physkeys_fill_old[kc];
	int width, lvl, held = 0;

	if (fill == NoSymbol || ! xkb || ! XkbKeycodeInRange(xkb, kc)
	    || XkbKeyNumGroups(xkb, kc) != 2) {
		return 0;
	}
	width = XkbKeyGroupsWidth(xkb, kc);
	syms = XkbKeySymsPtr(xkb, kc);
	for (lvl = 0; lvl < width && lvl < 2; lvl++) {
		if (syms[width + lvl] == fill
		    || (old != NoSymbol && syms[width + lvl] == old)) {
			held = 1;
		}
	}
	if (! held) {
		return 0;
	}
	if (XkbGetNames(dpy, XkbGroupNamesMask, xkb) != Success
	    || ! xkb->names) {
		return 0;
	}
	return xkb->names->groups[XkbGroup2Index] == None;
}

/*
 * Make group 2 of kc hold ks at level (0 or 1, the level the live Shift
 * and Lock pick for a cased character, else 0), for one physical press.
 * The key gets a second group with a one-level type for a caseless
 * character (Hebrew), or ALPHABETIC with both cases for a cased one, so
 * Lock and Shift give the exact character.  1 when group 2 already holds
 * ks at level, 2 when it was filled now, 0 when the fill was skipped: the
 * character or its other case is in group 1 of some key, the key has a
 * second group that is not ours, it has actions, or the keymap lock is
 * busy.  Call with the X lock held, after physkeys_map().
 */
static int physkeys_fill(KeyCode kc, KeySym ks, int level) {
	XkbDescPtr xkb = physkeys_xkb;
	XkbMapChangesRec changes;
	KeySym lower, upper, partner, *syms;
	int types[XkbNumKbdGroups], groups, width, cased, ours = 0, i;

	physkeys_case(ks, &lower, &upper);
	cased = lower != upper;
	partner = ks == lower ? upper : lower;
	if (physkeys_in_layout(ks) || (cased && physkeys_in_layout(partner))) {
		if (debug_keyboard) {
			rfbLog("physkeys: 0x%lx or 0x%lx is in group 1 of a key, "
			    "by keysym\n", ks, partner);
		}
		return 0;
	}
	groups = XkbKeyNumGroups(xkb, kc);
	if (groups == 2) {
		/* a fill to use again, checked against the server */
		width = XkbKeyGroupsWidth(xkb, kc);
		syms = XkbKeySymsPtr(xkb, kc);
		if (level < width && syms[width + level] == ks && (! cased
		    || (width > 1 && syms[width + (1 - level)] == partner))) {
			return 1;
		}
		/*
		 * ours only while it still holds what we put there: a keymap
		 * change since (setxkbmap us,ru) gave the key a group of its
		 * own.  physkeys_filled[] stays set, so the keysym path still
		 * never presses the key for its group 2.
		 */
		ours = physkeys_filled[kc] && physkeys_ours(kc);
	}
	if (groups < 1 || groups > 2 || (groups == 2 && ! ours)) {
		if (debug_keyboard) {
			rfbLog("physkeys: keycode %d has %d groups, not ours, "
			    "not filled\n", (int) kc, groups);
		}
		return 0;
	}
	if (! physkeys_trylock()) {
		if (debug_keyboard) {
			rfbLog("physkeys: keymap lock busy, keycode %d not "
			    "filled\n", (int) kc);
		}
		return 0;
	}
	/* the reply holds nothing for a key without actions */
	XkbGetKeyActions(dpy, kc, 1, xkb);
	if (! xkb->server) {
		XkbAllocServerMap(xkb, XkbKeyActionsMask, 0);
	}
	XkbGetNames(dpy, XkbKeyTypeNamesMask, xkb);
	types[XkbGroup1Index] = XkbKeyKeyTypeIndex(xkb, kc, XkbGroup1Index);
	types[XkbGroup2Index] = cased ? physkeys_type("ALPHABETIC", 2)
	    : physkeys_type("ONE_LEVEL", 1);
	if (types[XkbGroup2Index] < 0 || (cased ? level > 1 : level != 0)
	    || ! xkb->server || XkbKeyHasActions(xkb, kc)) {
		if (debug_keyboard) {
			rfbLog("physkeys: keycode %d not filled: cased %d "
			    "0x%lx/0x%lx type %d of %d, actions %d\n", (int) kc,
			    cased, lower, upper, types[XkbGroup2Index],
			    xkb->map->num_types, xkb->server
			    ? (int) XkbKeyHasActions(xkb, kc) : -1);
		}
		physkeys_unlock();
		return 0;
	}
	memset(&changes, 0, sizeof(changes));
	if (XkbChangeTypesOfKey(xkb, kc, 2, XkbGroup2Mask, types, &changes)
	    != Success) {
		physkeys_unlock();
		return 0;
	}
	width = XkbKeyGroupsWidth(xkb, kc);
	syms = XkbKeySymsPtr(xkb, kc);
	for (i = 0; i < width; i++) {
		syms[width + i] = NoSymbol;
	}
	syms[width + level] = ks;
	if (cased) {
		syms[width + 1 - level] = partner;
	}
	changes.changed |= XkbKeySymsMask;
	changes.first_key_sym = kc;
	changes.num_key_syms = 1;
	if (debug_keyboard) {
		rfbLog("physkeys: XkbChangeMap keycode %d group 2 level %d "
		    "0x%lx\n", (int) kc, level + 1, ks);
	}
	/*
	 * recorded first: a crash just after the change still leaves it;
	 * a refill keeps the character it replaces in the record as well
	 */
	physkeys_filled[kc] = 1;
	physkeys_fill_old[kc] = ours ? physkeys_fill_sym[kc] : NoSymbol;
	physkeys_fill_sym[kc] = ks;
	physkeys_record_write();
	XkbChangeMap(dpy, xkb, &changes);
	XSync(dpy, False);
	physkeys_fill_old[kc] = NoSymbol;
	keymap_settle_pending = 1;
	keymap_settle();
	physkeys_unlock();
	return 2;
}

/*
 * Plain typing in always mode: group 1 of the key when it gives the
 * character, by keysym when some other key's group 1 has it, else group 2
 * of the key filled with it.  Call with the X lock held.
 */
static int physkeys_typing(rfbKeySym keysym, KeyCode phys,
    unsigned int mods, KeyCode *kc) {
	KeySym lower, upper;
	int level = 0, filled;

	/* chords mode; a dead key or IME press, which keyboard() drops */
	if (physkeys_mode != 2 || keysym == NoSymbol || ! physkeys_map()) {
		if (debug_keyboard) {
			rfbLog("physkeys: typing 0x%x by keysym (mode %d, map "
			    "%p)\n", (unsigned int) keysym, physkeys_mode,
			    (void *) physkeys_xkb);
		}
		return PK_KEYSYM;
	}
	if (physkeys_sym(phys, 0, mods) == (KeySym) keysym) {
		*kc = phys;
		return PK_GROUP1;
	}
	physkeys_case((KeySym) keysym, &lower, &upper);
	if (lower != upper) {
		/* ALPHABETIC: Shift or Lock, not both, is level 2 */
		level = ! (mods & ShiftMask) != ! (mods & LockMask);
	}
	filled = physkeys_fill(phys, (KeySym) keysym, level);
	/* a new fill is checked as the server applied it, not as we sent it */
	if (! filled || (filled == 2 && ! physkeys_map())) {
		return PK_KEYSYM;
	}
	if (physkeys_sym(phys, 1, mods) != (KeySym) keysym) {
		if (debug_keyboard) {
			rfbLog("physkeys: keycode %d group 2 gives 0x%lx, not "
			    "0x%lx\n", (int) phys, physkeys_sym(phys, 1, mods),
			    (unsigned long) keysym);
		}
		return PK_KEYSYM;
	}
	*kc = phys;
	return PK_GROUP2;
}

/*
 * Which way a key press goes, and the key for a physical one.  Call with
 * the X lock held.
 */
static int physkeys_path(rfbKeySym keysym, unsigned int qnum, KeyCode *kc) {
	KeyCode phys = qnum < 0x100 ? (KeyCode) physkeys_qnum_to_evdev[qnum] : 0;
	unsigned int mods;

	/* no physical key or a spare one, a modifier, or a -remap keysym */
	if (! phys || ! physkeys_safe(phys) || physkeys_modifier(keysym)
	    || physkeys_remapped(keysym)) {
		return PK_KEYSYM;
	}
	if (! physkeys_chord(&mods)) {
		return physkeys_typing(keysym, phys, mods, kc);
	}
	/* an ASCII letter (AZERTY Ctrl+A): its US key, Shift as held */
	if ((keysym >= XK_a && keysym <= XK_z) ||
	    (keysym >= XK_A && keysym <= XK_Z)) {
		KeyCode us = physkeys_us_letter[(keysym | 0x20) - XK_a];
		if (! us || ! physkeys_safe(us)) {
			return PK_KEYSYM;
		}
		*kc = us;
		return PK_US_LETTER;
	}
	/* Hebrew Ctrl+C or Ctrl+Q, AZERTY Ctrl+1: the letter or digit key */
	if (physkeys_letter_or_digit_key(qnum)
	    && ! (keysym >= XK_0 && keysym <= XK_9)) {
		*kc = phys;
		return PK_GROUP1;
	}
	/* other ASCII (German Ctrl+-): by keysym */
	if (keysym >= 0x20 && keysym <= 0x7e) {
		return PK_KEYSYM;
	}
	/* anything else, or no keysym: the physical key */
	*kc = phys;
	return PK_GROUP1;
}

/*
 * Send one key event in group (0 or 1).  The group is locked, the key
 * pressed or released and group 1 locked again inside a server grab, so a
 * program that reads the group and later locks it back (xdotool) never
 * sees group 2.  Call with the X lock held.
 */
static void physkeys_lock_press(KeyCode kc, int group, Bool down) {
	if (! physkeys_mode) {
		XTestFakeKeyEvent_wr(dpy, physkeys_dev_id, kc, down, CurrentTime);
		return;
	}
	XGrabServer(dpy);
	XkbLockGroup(dpy, XkbUseCoreKbd, (unsigned int) group);
	XTestFakeKeyEvent_wr(dpy, physkeys_dev_id, kc, down, CurrentTime);
	if (group != 0) {
		XkbLockGroup(dpy, XkbUseCoreKbd, 0);
	}
	XUngrabServer(dpy);
	XFlush_wr(dpy);
}

/* a key event of the keysym way, in group 1; call with the X lock held */
static void physkeys_xtest(int dev_id, KeyCode kc, Bool down) {
	physkeys_dev_id = dev_id;
	physkeys_lock_press(kc, 0, down);
}

/* press or release a physical key, call with the X lock held */
static void physkeys_press(int dev_id, KeyCode kc, int group, rfbBool down) {
	if (debug_keyboard) {
		rfbLog("physkeys: keycode %d group %d %s\n", (int) kc, group + 1,
		    down ? "down" : "up");
	}
	physkeys_dev_id = dev_id;
	physkeys_lock_press(kc, group, (Bool) down);
}

/*
 * Whether keyboard() would let a key of cl through to the X server: its
 * gates run before physkeys_path() may change the keymap for the key.
 */
static int physkeys_gates_open(rfbClientPtr cl) {
	allowed_input_t input;

	if (threads_drop_input || unixpw_in_progress || view_only
	    || pipeinput_fh != NULL || pipeinput_int) {
		return 0;
	}
	get_allowed_input(cl, &input);
	return input.keystroke != 0;
}

/* one QEMU extended key event from a client */
static void physkeys_key(rfbClientPtr cl, struct physkeys_client *pc,
    rfbBool down, rfbKeySym keysym, unsigned int qnum) {
	int path = PK_KEYSYM, group = 0;
	int slot = pc && qnum < 0x100 ? (int) qnum : -1;
	KeyCode kc = 0;
	rfbKeySym gate = keysym;

	if (slot >= 0 && pc->held[slot]) {
		/*
		 * a repeat or the release: the way the key went down, even if
		 * a Control pressed or let go since would choose another
		 */
		path = pc->path[slot];
		kc = pc->kc[slot];
		group = pc->group[slot];
	} else if (slot >= 0 && down && physkeys_usable()
	    && physkeys_gates_open(cl)) {
		X_LOCK;
		path = physkeys_path(keysym, (unsigned int) slot, &kc);
		X_UNLOCK;
		group = path == PK_GROUP2 ? 1 : 0;
	}
	if (debug_keyboard) {
		rfbLog("physkeys: %s qnum 0x%x keysym 0x%x path %d keycode %d\n",
		    down ? "down" : "up", qnum, (unsigned int) keysym, path,
		    (int) kc);
	}
	if (path == PK_KEYSYM) {
		/* the stock way; keyboard() drops a keysym of 0 */
		keyboard(down, keysym, cl);
	} else {
		if (gate == NoSymbol) {
			/* the gates want a keysym: the key's own */
			gate = physkeys_snap[kc][0] != NoSymbol
			    ? physkeys_snap[kc][0] : physkeys_snap[kc][1];
		}
		physkeys_override.kc = kc;
		physkeys_override.group = group;
		physkeys_override.active = 1;
		keyboard(down, gate, cl);
		if (physkeys_override.active) {
			/* a gate dropped it: a new press is not held */
			physkeys_override.active = 0;
			if (down && ! pc->held[slot]) {
				return;
			}
		}
	}
	if (slot < 0) {
		return;
	}
	if (down) {
		pc->held[slot] = 1;
		pc->path[slot] = (unsigned char) path;
		pc->kc[slot] = kc;
		pc->group[slot] = (unsigned char) group;
		pc->sym[slot] = keysym;
	} else {
		pc->held[slot] = 0;
		pc->path[slot] = PK_KEYSYM;
		pc->kc[slot] = 0;
		pc->group[slot] = 0;
		pc->sym[slot] = NoSymbol;
	}
}

/*
 * Release every key a client still holds, the way each went down: a
 * physical one on its key in its group, one of the keysym way through
 * keyboard(), as its release would have come.  Call without the X lock.
 */
static void physkeys_release_held(struct physkeys_client *pc) {
	ClientData *cd;
	int slot, path;
	rfbKeySym sym;

	for (slot = 0; slot < 256; slot++) {
		if (! pc->held[slot]) {
			continue;
		}
		path = pc->path[slot];
		sym = pc->sym[slot];
		pc->held[slot] = 0;
		pc->path[slot] = PK_KEYSYM;
		pc->sym[slot] = NoSymbol;
		if (debug_keyboard) {
			rfbLog("physkeys: releasing qnum 0x%x keysym 0x%x path %d "
			    "keycode %d, still held\n", slot, (unsigned int) sym,
			    path, (int) pc->kc[slot]);
		}
		if (path != PK_KEYSYM) {
			cd = pc->cl ? (ClientData *) pc->cl->clientData : NULL;
			X_LOCK;
			physkeys_press(cd ? cd->kbd_id : -1, pc->kc[slot],
			    pc->group[slot], FALSE);
			XFlush_wr(dpy);
			X_UNLOCK;
		} else if (sym != NoSymbol && pc->cl) {
			keyboard(FALSE, sym, pc->cl);
		}
		pc->kc[slot] = 0;
		pc->group[slot] = 0;
	}
}

/*
 * Under the keymap lock: lock group 1 (removing a group does not unlock
 * it), then remove group 2 from each key x11vnc filled that still holds
 * the character put there (physkeys_ours()), and write the record.  A key
 * someone else has changed since, or given actions, is left as it is and
 * is no longer ours; one whose removal failed stays in the record.  While
 * the lock is busy (another program is typing, and xdotool locks the group
 * of each key it sends) neither is done, and the record keeps the keys for
 * the next cleanup.  Call with the X lock held.
 */
static void physkeys_clean_keymap(Display *d) {
	XkbDescPtr xkb;
	XkbMapChangesRec changes;
	KeySym ks;
	int types[XkbNumKbdGroups], kc, ours, removed;

	/*
	 * nothing filled: group 2 was never locked, and no X request is made
	 * (this also runs in the signal handler, see physkeys_cleanup())
	 */
	for (kc = 0; kc < 0x100; kc++) {
		if (physkeys_fill_sym[kc] != NoSymbol) {
			break;
		}
	}
	if (kc == 0x100) {
		return;
	}
	if (! physkeys_trylock()) {
		rfbLog("physical keys: keymap lock busy, group and second groups "
		    "kept for the next cleanup\n");
		return;
	}
	XkbLockGroup(d, XkbUseCoreKbd, 0);
	XFlush_wr(d);
	if (! physkeys_map()) {
		physkeys_unlock();
		return;
	}
	xkb = physkeys_xkb;
	for (kc = 0; kc < 0x100; kc++) {
		if ((ks = physkeys_fill_sym[kc]) == NoSymbol) {
			continue;
		}
		removed = 0;
		ours = physkeys_ours((KeyCode) kc);
		if (ours) {
			/* as in physkeys_fill(): no reply for a key without actions */
			XkbGetKeyActions(dpy, kc, 1, xkb);
			if (! xkb->server) {
				XkbAllocServerMap(xkb, XkbKeyActionsMask, 0);
			}
			/* x11vnc fills only keys without actions */
			if (xkb->server && XkbKeyHasActions(xkb, kc)) {
				ours = 0;
			}
		}
		if (ours && xkb->server) {
			memset(&changes, 0, sizeof(changes));
			types[XkbGroup1Index] = XkbKeyKeyTypeIndex(xkb, kc,
			    XkbGroup1Index);
			if (XkbChangeTypesOfKey(xkb, kc, 1, XkbGroup1Mask, types,
			    &changes) == Success) {
				changes.changed |= XkbKeySymsMask;
				changes.first_key_sym = kc;
				changes.num_key_syms = 1;
				XkbChangeMap(dpy, xkb, &changes);
				removed = 1;
			}
		}
		if (debug_keyboard || ! removed) {
			rfbLog("physical keys: keycode %d group 2 0x%lx %s\n", kc,
			    (unsigned long) ks, removed ? "removed" : ours
			    ? "not removed, kept for the next cleanup"
			    : "changed by someone else, left as it is");
		}
		if (removed || ! ours) {
			physkeys_fill_sym[kc] = NoSymbol;
			physkeys_fill_old[kc] = NoSymbol;
		}
		if (removed) {
			physkeys_filled[kc] = 0;
		}
	}
	XSync(dpy, False);
	physkeys_record_write();
	physkeys_unlock();
}

/*
 * The fills a killed x11vnc left (-physical_keys_record): remove those
 * still in place.  Once, when the display has opened, in any mode.  Call
 * with the X lock held.
 */
static void physkeys_cleanup_from_record(Display *d) {
	char *path = physkeys_option(physical_keys_record,
	    "X11VNC_PHYSICAL_KEYS_RECORD");
	char line[256];
	unsigned long ks, old;
	FILE *in;
	int kc, got, n = 0;

	if (! d || raw_fb || ! xkb_present || ! path || ! *path
	    || (in = fopen(path, "r")) == NULL) {
		return;
	}
	while (fgets(line, sizeof(line), in)) {
		/* "<keycode> <keysym>", and the replaced one during a refill */
		old = NoSymbol;
		got = sscanf(line, "%d %lx %lx", &kc, &ks, &old);
		if (got >= 2 && kc >= 8 && kc < 0x100 && ks != NoSymbol) {
			physkeys_filled[kc] = 1;
			physkeys_fill_sym[kc] = (KeySym) ks;
			physkeys_fill_old[kc] = got == 3 ? (KeySym) old : NoSymbol;
			n++;
		}
	}
	fclose(in);
	if (n) {
		rfbLog("physical keys: %d second groups recorded by an earlier "
		    "x11vnc\n", n);
		physkeys_clean_keymap(d);
		XFlush_wr(d);
	}
}

/*
 * noVNC turns the event on when it sees a rect of encoding -258.  0 when
 * the write failed and the client was closed.
 */
static int physkeys_confirm(rfbClientPtr cl) {
	char buf[sz_rfbFramebufferUpdateMsg + sz_rfbFramebufferUpdateRectHeader];
	rfbFramebufferUpdateMsg fu;
	rfbFramebufferUpdateRectHeader rh;
	int ok = 1;

	memset(&fu, 0, sizeof(fu));
	memset(&rh, 0, sizeof(rh));
	fu.type = rfbFramebufferUpdate;
	fu.nRects = Swap16IfLE(1);
	rh.encoding = Swap32IfLE(rfbEncodingQemuExtendedKeyEvent);
	memcpy(buf, &fu, sz_rfbFramebufferUpdateMsg);
	memcpy(buf + sz_rfbFramebufferUpdateMsg, &rh,
	    sz_rfbFramebufferUpdateRectHeader);
	LOCK(cl->sendMutex);
	if (rfbWriteExact(cl, buf, sizeof(buf)) < 0) {
		rfbLogPerror("physkeys: write");
		rfbCloseClient(cl);
		ok = 0;
	}
	UNLOCK(cl->sendMutex);
	return ok;
}

/*
 * libvncserver asks the extension about every encoding it does not know
 * once the extension is on for a client, so only -258 is taken.
 */
static rfbBool physkeys_enable(rfbClientPtr cl, void **data, int encoding) {
	struct physkeys_client *pc = NULL, **p;

	if (encoding != (int) rfbEncodingQemuExtendedKeyEvent
	    || ! physkeys_usable()) {
		return FALSE;
	}
	if (*data == NULL) {
		pc = (struct physkeys_client *)
		    calloc(1, sizeof(struct physkeys_client));
		if (pc == NULL) {
			return FALSE;
		}
		pc->cl = cl;
		pc->next = physkeys_clients;
		physkeys_clients = pc;
		*data = pc;
	}
	if (! physkeys_confirm(cl) && pc) {
		/*
		 * rfbCloseClient() ran before libvncserver enables the
		 * extension for cl, so physkeys_close() has not seen this
		 * record, and the extension is then enabled with no data:
		 * drop it here, or it outlives cl.  An earlier record (a
		 * repeated SetEncodings) physkeys_close() frees.
		 */
		for (p = &physkeys_clients; *p; p = &(*p)->next) {
			if (*p == pc) {
				*p = pc->next;
				break;
			}
		}
		free(pc);
		*data = NULL;
	}
	return TRUE;
}

/* libvncserver has read only the message type */
static rfbBool physkeys_message(rfbClientPtr cl, void *data,
    const rfbClientToServerMsg *msg) {
	unsigned char subtype, b[10];
	int n;

	if (msg->type != rfbQemuEvent) {
		return FALSE;
	}
	if ((n = rfbReadExact(cl, (char *) &subtype, 1)) <= 0) {
		goto gone;
	}
	if (subtype != 0) {
		/* its length is unknown */
		rfbLog("physical keys: QEMU message %d is unknown, closing "
		    "the client\n", (int) subtype);
		rfbCloseClient(cl);
		return TRUE;
	}
	if ((n = rfbReadExact(cl, (char *) b, sizeof(b))) <= 0) {
		goto gone;
	}
	if (! cl->viewOnly) {
		physkeys_key(cl, (struct physkeys_client *) data,
		    (b[0] << 8 | b[1]) != 0,
		    (rfbKeySym) ((unsigned long) b[2] << 24 | b[3] << 16
		    | b[4] << 8 | b[5]),
		    (unsigned int) ((unsigned long) b[6] << 24 | b[7] << 16
		    | b[8] << 8 | b[9]));
	}
	return TRUE;
gone:
	if (n != 0) {
		rfbLogPerror("physkeys: read");
	}
	rfbCloseClient(cl);
	return TRUE;
}

/* the client is going: it can no longer release the keys it holds */
static void physkeys_close(rfbClientPtr cl, void *data) {
	struct physkeys_client *pc = (struct physkeys_client *) data, **p;

	if (! cl || ! pc) {
		return;
	}
	physkeys_release_held(pc);
	for (p = &physkeys_clients; *p; p = &(*p)->next) {
		if (*p == pc) {
			*p = pc->next;
			break;
		}
	}
	free(pc);
}

static int physkeys_encodings[] = {
	(int) rfbEncodingQemuExtendedKeyEvent, 0
};

static rfbProtocolExtension physkeys_extension = {
	NULL,			/* newClient: only for clients that ask */
	NULL,			/* init */
	physkeys_encodings,
	physkeys_enable,
	physkeys_message,
	physkeys_close,
	NULL,			/* usage */
	NULL,			/* processArgument */
	NULL			/* next */
};
#else
#define PHYSKEYS 0
#endif	/* !NO_X11 && HAVE_XKEYBOARD && !SKIP_XKB */

/*
 * When the last client has gone and when x11vnc exits: release the keys
 * clients still hold, then under the keymap lock lock group 1 (removing a
 * group does not unlock it), remove group 2 from the keys x11vnc filled
 * whose group 2 still holds what it put there, and clear the record
 * (physkeys_clean_keymap()).  A second group someone else set is never in
 * the record, so it is never touched.  Takes the X lock itself; call
 * without it.
 *
 * interrupted() calls this from the signal handler, where an Xlib call can
 * wait forever for the display lock that the interrupted code holds.  So
 * with nothing filled and no key held, which is always so in chords mode
 * once the keys are up, it makes no X request at all, as stock x11vnc
 * makes none there without -add_keysyms keycodes or -clear_mods.
 */
void physkeys_cleanup(Display *d) {
#if PHYSKEYS
	struct physkeys_client *pc;
	int kc, filled = 0, held = 0;

	if (! d || raw_fb || ! xkb_present) {
		return;
	}
	for (kc = 0; kc < 0x100; kc++) {
		if (physkeys_fill_sym[kc] != NoSymbol) {
			filled = 1;
		}
	}
	for (pc = physkeys_clients; pc; pc = pc->next) {
		for (kc = 0; kc < 0x100; kc++) {
			if (pc->held[kc]) {
				held = 1;
			}
		}
	}
	if (! filled && ! held) {
		return;
	}
	/* SIGTERM may come between physkeys_key() setting it and keyboard() */
	physkeys_override.active = 0;
	for (pc = physkeys_clients; pc; pc = pc->next) {
		physkeys_release_held(pc);
	}
	X_LOCK;
	physkeys_clean_keymap(d);
	XFlush_wr(d);
	X_UNLOCK;
#else
	if (! d) {}
#endif
}

/*
 * Read -physical_keys (or X11VNC_PHYSICAL_KEYS) and, when it is chords or
 * always and x11vnc runs with -xkb on evdev keycodes, offer the QEMU
 * extended key event.  x11vnc.c has checked the option's value already.
 */
void physkeys_register(rfbScreenInfoPtr screen) {
	char *env = physkeys_option(physical_keys_str, "X11VNC_PHYSICAL_KEYS");

	if (! screen) {}
	physkeys_mode = 0;
#if PHYSKEYS
	if (dpy && ! physkeys_record_read) {
		/* whatever the mode now: a killed x11vnc may have used another */
		physkeys_record_read = 1;
		X_LOCK;
		physkeys_cleanup_from_record(dpy);
		X_UNLOCK;
	}
#endif
	if (env && ! strcmp(env, "chords")) {
		physkeys_mode = 1;
	} else if (env && ! strcmp(env, "always")) {
		physkeys_mode = 2;
	} else if (env && *env && strcmp(env, "off")) {
		rfbLog("physical keys: X11VNC_PHYSICAL_KEYS=%s is not off, "
		    "chords or always, so off\n", env);
	}
	if (! physkeys_mode) {
		return;
	}
#if PHYSKEYS
	if (physkeys_usable()) {
		int evdev;

		X_LOCK;
		evdev = physkeys_evdev();
		if (evdev) {
			physkeys_snapshot();
		}
		X_UNLOCK;
		if (evdev) {
			rfbRegisterProtocolExtension(&physkeys_extension);
			rfbLog("physical keys: %s\n",
			    physkeys_mode == 2 ? "always" : "chords");
			return;
		}
	}
	rfbLog("physical keys need -xkb on evdev keycodes, without -threads, "
	    "-multiptr or -nomodtweak: off\n");
#else
	rfbLog("physical keys need XKEYBOARD support: off\n");
#endif
	physkeys_mode = 0;
}

/*
 * key event handler.  See the above functions for contortions for
 * running under -modtweak.
 */
static rfbClientPtr last_keyboard_client = NULL;

void keyboard(rfbBool down, rfbKeySym keysym, rfbClientPtr client) {
	KeyCode k;
	int idx, isbutton = 0;
	allowed_input_t input;
	time_t now = time(NULL);
	double tnow;
	static int skipped_last_down;
	static rfbBool last_down;
	static rfbKeySym last_keysym = NoSymbol;
	static rfbKeySym max_keyrepeat_last_keysym = NoSymbol;
	static double max_keyrepeat_last_time = 0.0;
#ifdef MAX_KEYREPEAT
	static double max_keyrepeat_always = -1.0;
#endif
        ClientData *cd = (ClientData *) client->clientData;

	if (threads_drop_input) {
		return;
	}

	dtime0(&tnow);
	got_keyboard_calls++;

	if (debug_keyboard) {
		char *str;
		X_LOCK;
		str = XKeysymToString((KeySym) keysym);
		X_UNLOCK;
		rfbLog("# keyboard(%s, 0x%x \"%s\") uip=%d  %.4f\n",
		    down ? "down":"up", (int) keysym, str ? str : "null",
		    unixpw_in_progress, tnow - x11vnc_start);
	}

	if (keysym <= 0) {
		rfbLog("keyboard: skipping 0x0 keysym\n");
		return;
	}
	
	if (unixpw_in_progress) {
		if (unixpw_denied) {
			rfbLog("keyboard: ignoring keystroke 0x%x in "
			    "unixpw_denied=1 state\n", (int) keysym);
			return;
		}
		if (client != unixpw_client) {
			rfbLog("keyboard: skipping other client in unixpw\n");
			return;
		}

		unixpw_keystroke(down, keysym, 0);

		return;
	}

	if (skip_duplicate_key_events) {
		if (keysym == last_keysym && down == last_down) {
			if (debug_keyboard) {
				rfbLog("skipping dup key event: %d 0x%x\n",
				    down, keysym);
			}
			return;
		}
	}

	if (skip_lockkeys) {
		/*  we don't handle XK_ISO*_Lock or XK_Kana_Lock ... */
		if (keysym == XK_Scroll_Lock || keysym == XK_Num_Lock ||
		    keysym == XK_Caps_Lock || keysym == XK_Shift_Lock) {
			if (debug_keyboard) {
				rfbLog("skipping lock key event: %d 0x%x\n",
				    down, keysym);
			}
			return;
		} else if (keysym >= XK_KP_0 && keysym <= XK_KP_9) {
			/* ugh this is probably what they meant... assume NumLock. */
			if (debug_keyboard) {
				rfbLog("changed KP digit to regular digit: %d 0x%x\n",
				    down, keysym);
			}
			keysym = (keysym - XK_KP_0) + XK_0;
		} else if (keysym == XK_KP_Decimal) {
			if (debug_keyboard) {
				rfbLog("changed XK_KP_Decimal to XK_period: %d 0x%x\n",
				    down, keysym);
			}
			keysym = XK_period; 
		}
	}

	INPUT_LOCK;

	last_down = down;
	last_keysym = keysym;
	last_keyboard_time = tnow;

	last_rfb_down = down;
	last_rfb_keysym = keysym;
	last_rfb_keytime = tnow;
	last_rfb_key_accepted = FALSE;

	if (key_history_idx == -1) {
		for (idx=0; idx<KEY_HIST; idx++) {
			key_history[idx].sym = NoSymbol;
			key_history[idx].down = FALSE;
			key_history[idx].time = 0.0;
		}
	}
	idx = ++key_history_idx;
	if (key_history_idx >= KEY_HIST) {
		key_history_idx = 0;
		idx = 0;
	}
	key_history[idx].sym = keysym;
	key_history[idx].down = down;
	key_history[idx].time = tnow;

	if (down && (keysym == XK_Alt_L || keysym == XK_Super_L)) {
		int i, k, run = 0, ups = 0;
		double delay = 1.0;
		KeySym ks;
		for (i=0; i<16; i++) {
			k = idx - i;
			if (k < 0) k += KEY_HIST;
			if (!key_history[k].down) {
				ups++;
				continue;
			}
			ks = key_history[k].sym;
			if (key_history[k].time < tnow - delay) {
				break;
			} else if (ks == keysym && ks == XK_Alt_L) {
				run++;
			} else if (ks == keysym && ks == XK_Super_L) {
				run++;
			} else {
				break;
			}
		}
		if (ups < 2) {
			;
		} else if (run == 3 && keysym == XK_Alt_L) {
			rfbLog("3*Alt_L, calling: refresh_screen(0)\n");
			refresh_screen(0);
		} else if (run == 4 && keysym == XK_Alt_L) {
			rfbLog("4*Alt_L, setting: do_copy_screen\n");
			do_copy_screen = 1;
		} else if (run == 5 && keysym == XK_Alt_L) {
			;
		} else if (run == 3 && keysym == XK_Super_L) {
			rfbLog("3*Super_L, calling: set_xdamage_mark()\n");
			set_xdamage_mark(0, 0, dpy_x, dpy_y);
		} else if (run == 4 && keysym == XK_Super_L) {
			rfbLog("4*Super_L, calling: check_xrecord_reset()\n");
			check_xrecord_reset(1);
		} else if (run == 5 && keysym == XK_Super_L) {
			rfbLog("5*Super_L, calling: push_black_screen(0)\n");
			push_black_screen(0);
		}
	}

#ifdef MAX_KEYREPEAT 
	if (max_keyrepeat_always < 0.0) {
		if (getenv("MAX_KEYREPEAT")) {
			max_keyrepeat_always = atof(getenv("MAX_KEYREPEAT"));
		} else {
			max_keyrepeat_always = 0.0;
		}
	}
	if (max_keyrepeat_always > 0.0) {
		max_keyrepeat_time = max_keyrepeat_always;
	}
#endif
	if (!down && skipped_last_down) {
		int db = debug_scroll;
		if (keysym == max_keyrepeat_last_keysym) {
			skipped_last_down = 0;
			if (db) rfbLog("--- scroll keyrate skipping 0x%lx %s "
			    "%.4f  %.4f\n", keysym, down ? "down":"up  ",
			    tnow - x11vnc_start, tnow - max_keyrepeat_last_time); 
			INPUT_UNLOCK;
			return;
		}
	}
	if (down && max_keyrepeat_time > 0.0) {
		int skip = 0;
		int db = debug_scroll;

		if (max_keyrepeat_last_keysym != NoSymbol &&
		    max_keyrepeat_last_keysym != keysym) {
			;
		} else {
			if (tnow < max_keyrepeat_last_time+max_keyrepeat_time) {
				skip = 1;
			}
		}
		max_keyrepeat_time = 0.0;
		if (skip) {
			if (db) rfbLog("--- scroll keyrate skipping 0x%lx %s "
			    "%.4f  %.4f\n", keysym, down ? "down":"up  ",
			    tnow - x11vnc_start, tnow - max_keyrepeat_last_time); 
			max_keyrepeat_last_keysym = keysym;
			skipped_last_down = 1;
			INPUT_UNLOCK;
			return;
		} else {
			if (db) rfbLog("--- scroll keyrate KEEPING  0x%lx %s "
			    "%.4f  %.4f\n", keysym, down ? "down":"up  ",
			    tnow - x11vnc_start, tnow - max_keyrepeat_last_time); 
		}
	}
	max_keyrepeat_last_keysym = keysym;
	max_keyrepeat_last_time = tnow;
	skipped_last_down = 0;
	last_rfb_key_accepted = TRUE;

	if (pipeinput_fh != NULL || pipeinput_int) {
		pipe_keyboard(down, keysym, client);	/* MACOSX here. */
		if (! pipeinput_tee) {
			if (! view_only || raw_fb) {	/* raw_fb hack */
				last_keyboard_client = client;
				last_event = last_input = now;
				last_keyboard_input = now;
		
				last_keysym = keysym;

				last_rfb_down = down;
				last_rfb_keysym = keysym;
				last_rfb_keytime = tnow;
				last_rfb_key_injected = dnow();

				got_user_input++;
				got_keyboard_input++;
			}
			INPUT_UNLOCK;
			return;
		}
	}

	if (view_only) {
		INPUT_UNLOCK;
		return;
	}
	get_allowed_input(client, &input);
	if (! input.keystroke) {
		INPUT_UNLOCK;
		return;
	}

	track_mod_state(keysym, down, TRUE);	/* ignores remaps */

	last_keyboard_client = client;
	last_event = last_input = now;
	last_keyboard_input = now;

	last_keysym = keysym;

	last_rfb_down = down;
	last_rfb_keysym = keysym;
	last_rfb_keytime = tnow;
	last_rfb_key_injected = dnow();

	got_user_input++;
	got_keyboard_input++;
	
	RAWFB_RET_VOID;


	apply_remap(&keysym, &isbutton);

	if (use_xrecord && ! xrecording && down) {

		if (!strcmp(scroll_copyrect, "never")) {
			;
		} else if (!strcmp(scroll_copyrect, "mouse")) {
			;
		} else if (skip_cr_when_scaling("scroll")) {
			;
		} else if (! xrecord_skip_keysym(keysym)) {
			snapshot_stack_list(0, 0.25);
			xrecord_watch(1, SCR_KEY);
			xrecord_set_by_keys = 1;
			xrecord_keysym = keysym;
		} else {
			if (debug_scroll) {
				char *str = XKeysymToString(keysym);
				rfbLog("xrecord_skip_keysym: %s\n",
				    str ? str : "NoSymbol");
			}
		}
	}

	if (isbutton) {
		int mask, button = (int) keysym;
		char *b, bstr[32];
		
		if (! down) {
			INPUT_UNLOCK;
			return;	/* nothing to send */
		}
		if (debug_keyboard) {
			rfbLog("keyboard(): remapping keystroke to button %d"
			    " click\n", button);
		}
		dtime0(&last_key_to_button_remap_time);

		X_LOCK;
		/*
		 * This in principle can be a little dicey... i.e. even
		 * remap the button click to keystroke sequences!
		 * Usually just will simulate the button click.
		 */
	
		/* loop over possible multiclicks: Button123 */
		sprintf(bstr, "%d", button);
		b = bstr;
		while (*b != '\0') {
			char t[2];
			int butt;
			t[0] = *b;
			t[1] = '\0';
			if (sscanf(t, "%d", &butt) == 1) {
				mask = 1<<(butt-1);
				do_button_mask_change(mask, butt, client);	/* down */
				mask = 0;
				do_button_mask_change(mask, butt, client);	/* up */
			}
			b++;
		}
		XFlush_wr(dpy);
		X_UNLOCK;
		INPUT_UNLOCK;
		return;
	}

#if PHYSKEYS
	if (physkeys_override.active) {
		/* the physical key the client pressed, see physkeys_key() */
		physkeys_override.active = 0;
		X_LOCK;
		physkeys_press(cd->kbd_id, physkeys_override.kc,
		    physkeys_override.group, down);
		XFlush_wr(dpy);
		X_UNLOCK;
		INPUT_UNLOCK;
		return;
	}
#endif

	if (use_modifier_tweak) {
		modifier_tweak_keyboard(down, keysym, client);
		X_LOCK;
		XFlush_wr(dpy);
		X_UNLOCK;
		INPUT_UNLOCK;
		return;
	}

	X_LOCK;

	k = XKeysymToKeycode(dpy, (KeySym) keysym);

	if (k != NoSymbol && added_keycode_stale((int) k, keysym)) {
		k = NoSymbol;
	}
	if (k == NoSymbol && add_keysyms && ! IsModifierKey(keysym)) {
		int new_kc = down ? add_keysym(keysym) : added_keycode_for(keysym);
		keymap_settle();
		if (new_kc) {
			k = new_kc;
		}
	}
	if (debug_keyboard) {
		char *str = XKeysymToString(keysym);
		rfbLog("keyboard(): KeySym 0x%x \"%s\" -> KeyCode 0x%x%s\n",
		    (int) keysym, str ? str : "null", (int) k,
		    k ? "" : " *ignored*");
	}


	if ( k != NoSymbol ) {
               
 XTestFakeKeyEvent_wr(dpy, cd->kbd_id, k, (Bool) down, CurrentTime);
		XFlush_wr(dpy);
	}

	X_UNLOCK;
	INPUT_UNLOCK;
}



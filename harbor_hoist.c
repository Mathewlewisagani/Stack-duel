/*
  HARBOR HOIST - 2-player crane duel for the NES (cc65 + neslib)
  A variation on Stack Duel (stack_duel.c).

  Each player's crane swings a shipping container. Press A to let go; it
  falls onto the stack below.
    - Land within PERFECT_DX pixels: it snaps straight, steadies your stack,
      and makes the opponent's next container swing faster.
    - Land off-center: it stays crooked. Sloppy landings make the stack sway.
    - Less than half on: it slides off and you lose a spare.
  Run out of spares and the other player wins.

  Design patterns used (search for the [TAG]):
    [GAME LOOP]      main()
    [UPDATE METHOD]  update_player(), once per player per frame
    [STATE]          MODE_FN (title/play/over) and CRANE_FN (per player)
    [EVENT QUEUE]    push_event() in gameplay, play_events() for sound
    [DIRTY FLAG]     hud_dirty: HUD text is redrawn only when it changes
    [FLYWEIGHT]      draw_box(): every container shares the same six tiles
*/

#include <string.h>

#include "neslib.h"
#include <nes.h>

#include "vrambuf.h"
//#link "vrambuf.c"

//#link "harbor_tiles.s"

/*{pal:"nes",layout:"nes"}*/
const char PALETTE[32] = {
  0x01,0x30,0x27,0x0F,   0x01,0x30,0x2A,0x0F,   // BG: P1 orange, P2 green
  0x01,0x30,0x10,0x0F,   0x01,0x30,0x10,0x0F,
  0x01,0x37,0x27,0x07,   0x01,0x36,0x16,0x06,   // sprites: P1 boxes
  0x01,0x3A,0x2A,0x0A,   0x01,0x3C,0x2C,0x0C,   // sprites: P2 boxes
};

// ---------------------------------------------------------------- tiles
#define T_BLANK 0x00
#define T_BOX   0x90      // six tiles: three top, three bottom
#define T_HOOK  0x96
#define T_RAIL  0x97
#define T_EDGE  0x98
#define T_WALL  0x99
#define T_WATER 0x9A
#define T_SPARE 0x9B
#define T_STAR  0x9C

// ---------------------------------------------------------------- tuning
#define BOX_HALF    12    // half a container's width in pixels
#define BOX_H       16
#define QUAY_Y      208   // top of the quay (row 26)
#define VISIBLE     4     // settled layers on screen (limited by 64 sprites)
#define SWING_Y     60    // container height at the middle of its swing
#define PERFECT_DX  2
#define SLOPPY_DX   6
#define MAX_LEAN    6
#define MAX_FALL    6
#define SPARES      3
#define RING        8     // remembered layers (power of 2, > VISIBLE)

// one full swing, -36..36 pixels
const signed char SWING[256] = {
  0,1,2,3,4,4,5,6,7,8,9,10,10,11,12,13,
  14,15,15,16,17,18,19,19,20,21,21,22,23,24,24,25,
  25,26,27,27,28,28,29,29,30,30,31,31,32,32,33,33,
  33,34,34,34,34,35,35,35,35,35,36,36,36,36,36,36,
  36,36,36,36,36,36,36,35,35,35,35,35,34,34,34,34,
  33,33,33,32,32,31,31,30,30,29,29,28,28,27,27,26,
  25,25,24,24,23,22,21,21,20,19,19,18,17,16,15,15,
  14,13,12,11,10,10,9,8,7,6,5,4,4,3,2,1,
  0,-1,-2,-3,-4,-4,-5,-6,-7,-8,-9,-10,-10,-11,-12,-13,
  -14,-15,-15,-16,-17,-18,-19,-19,-20,-21,-21,-22,-23,-24,-24,-25,
  -25,-26,-27,-27,-28,-28,-29,-29,-30,-30,-31,-31,-32,-32,-33,-33,
  -33,-34,-34,-34,-34,-35,-35,-35,-35,-35,-36,-36,-36,-36,-36,-36,
  -36,-36,-36,-36,-36,-36,-36,-35,-35,-35,-35,-35,-34,-34,-34,-34,
  -33,-33,-33,-32,-32,-31,-31,-30,-30,-29,-29,-28,-28,-27,-27,-26,
  -25,-25,-24,-24,-23,-22,-21,-21,-20,-19,-19,-18,-17,-16,-15,-15,
  -14,-13,-12,-11,-10,-10,-9,-8,-7,-6,-5,-4,-4,-3,-2,-1,
};

// ---------------------------------------------------------------- state
enum { CR_SWING, CR_FALL, CR_SLIDE, CR_SETTLE };
enum { MODE_TITLE, MODE_PLAY, MODE_OVER };
enum { EV_DROP, EV_LAND, EV_PERFECT, EV_MISS, EV_WIN };

typedef struct {
  signed char x[RING];    // layer offsets from the player's center line
  int bx, by;             // container in play: center offset, top edge
  byte crane;             // CR_*
  byte phase;             // position in the swing
  byte speed;             // phase steps per frame
  byte vy;                // fall speed
  byte gravity;           // counts frames between fall speed increases
  signed char slide;      // sideways direction when sliding off
  byte count;             // containers stacked, including the first
  byte shown;             // layers drawn
  byte sink;              // pixels the view still has to scroll
  byte lean;              // how far the stack sways, 0..MAX_LEAN
  byte sway;              // position in the sway
  byte boost;             // fast swings sent by the opponent
  byte spares;
  byte score;
  byte hud_dirty;
} Player;

Player players[2];
Player* pl;               // current player
byte cur;
byte mode;
byte frame;
byte pads[2];
byte oam;                 // next free sprite slot

const byte CENTER[2] = { 64, 192 };

// ---------------------------------------------------------------- sound
// [EVENT QUEUE] Gameplay only records what happened. Sound reacts later, so
// the rules never touch the audio hardware.
#define MAX_EVENTS 8      // power of 2
byte events[MAX_EVENTS];
byte ev_head, ev_tail;

#define REG(a) (*(volatile byte*)(a))

void push_event(byte e) {
  byte next = (ev_tail + 1) & (MAX_EVENTS - 1);
  if (next == ev_head) return;            // full: drop the sound
  events[ev_tail] = e;
  ev_tail = next;
}

void pulse1(byte vol, byte sweep, byte period, byte high) {
  REG(0x4000) = vol;
  REG(0x4001) = sweep;
  REG(0x4002) = period;
  REG(0x4003) = high;
}

void play_events(void) {
  while (ev_head != ev_tail) {
    switch (events[ev_head]) {
      case EV_DROP:    pulse1(0x84, 0x9A, 0x80, 0x08); break;
      case EV_LAND:                       // noise thud
        REG(0x400C) = 0x03; REG(0x400E) = 0x0C; REG(0x400F) = 0x08;
        break;
      case EV_PERFECT: pulse1(0x86, 0x9B, 0xD0, 0x08); break;
      case EV_MISS:    pulse1(0x4A, 0xA2, 0x80, 0x0A); break;
      case EV_WIN:     pulse1(0x8F, 0xAA, 0xFF, 0x08); break;
    }
    ev_head = (ev_head + 1) & (MAX_EVENTS - 1);
  }
}

// ---------------------------------------------------------------- stack
// how far the sway pushes the layer in a visible slot (0 = bottom)
int sway_at(byte slot) {
  int s = SWING[pl->sway];
  s = s * pl->lean;
  s = s * slot;
  return s / 128;
}

// top edge of a visible slot, ignoring any scroll in progress
int slot_y(byte slot) {
  int y = slot + 1;
  y = y * BOX_H;
  return QUAY_Y - y;
}

void hang_box(void) {
  byte s = 2 + pl->count / 6;             // taller stack, faster crane
  if (s > 5) s = 5;
  if (pl->boost) { --pl->boost; s += 2; }
  pl->speed = s;
  pl->crane = CR_SWING;
}

void lose_spare(void) {
  --pl->spares;
  pl->hud_dirty = 1;
  push_event(EV_MISS);
  if (pl->spares) hang_box();
  else pl->crane = CR_SETTLE;             // crane stays empty
}

void land_box(int dx, byte slot) {
  byte off = dx < 0 ? -dx : dx;
  if (off <= PERFECT_DX) {
    pl->bx -= dx;                         // snap straight
    if (pl->lean) --pl->lean;
    if (players[cur ^ 1].boost < 3) ++players[cur ^ 1].boost;
    push_event(EV_PERFECT);
  } else {
    if (off >= SLOPPY_DX && pl->lean < MAX_LEAN) ++pl->lean;
    push_event(EV_LAND);
  }
  pl->x[pl->count & (RING-1)] = pl->bx - sway_at(slot);
  if (pl->count < 250) ++pl->count;
  else pl->x[(pl->count - 1) & (RING-1)] = pl->x[pl->count & (RING-1)];
  ++pl->shown;
  if (pl->shown > VISIBLE) pl->sink = BOX_H;
  if (pl->score < 99) ++pl->score;
  pl->hud_dirty = 1;
  pl->crane = CR_SETTLE;
}

// ---------------------------------------------------------------- crane
// [STATE] one function per crane state, chosen through CRANE_FN

void crane_swing(void) {
  byte lift;
  pl->phase += pl->speed;
  pl->bx = SWING[pl->phase];
  lift = pl->bx < 0 ? -pl->bx : pl->bx;
  pl->by = SWING_Y - (lift >> 3);         // rises at the ends of the arc
  if (pads[cur] & PAD_A) {
    pl->vy = 1;
    pl->gravity = 0;
    pl->crane = CR_FALL;
    push_event(EV_DROP);
  }
}

void fall(void) {
  pl->by += pl->vy;
  if (++pl->gravity == 3) {
    pl->gravity = 0;
    if (pl->vy < MAX_FALL) ++pl->vy;
  }
}

void crane_fall(void) {
  byte slot = pl->shown;                  // the slot it would land in
  int target = slot_y(slot);
  int dx;
  fall();
  if (pl->by < target) return;
  pl->by = target;
  dx = pl->bx;
  dx -= pl->x[(pl->count - 1) & (RING-1)];
  dx -= sway_at(slot - 1);
  if (dx > -BOX_HALF && dx < BOX_HALF) {
    land_box(dx, slot);
  } else {
    pl->slide = dx < 0 ? -1 : 1;
    pl->crane = CR_SLIDE;
  }
}

void crane_slide(void) {
  fall();
  pl->bx += pl->slide;
  if (pl->bx < -50) pl->bx = -50;         // stay on our side of the screen
  if (pl->bx > 50) pl->bx = 50;
  if (pl->by >= QUAY_Y) lose_spare();
}

void crane_settle(void) {
  if (pl->sink) {                         // scroll the stack down one layer
    --pl->sink;
    if (pl->sink == 0) --pl->shown;
  } else if (pl->spares) {
    hang_box();
  }
}

void (* const CRANE_FN[])(void) = {
  crane_swing, crane_fall, crane_slide, crane_settle
};

// [UPDATE METHOD] advance one player by one frame
void update_player(byte p) {
  cur = p; pl = &players[p];
  ++pl->sway;
  CRANE_FN[pl->crane]();
}

// ---------------------------------------------------------------- drawing
// [FLYWEIGHT] a container is only a position and a palette; the picture is
// six tiles stored once in CHR ROM. 0x20 = behind the background: boxes that
// reach the quay slide out of sight behind it.
void draw_box(int cx, int top, byte pal) {
  byte x = cx - BOX_HALF;
  byte y = top - 1;                       // the NES draws sprites 1px low
  byte attr = pal;
  if (top > QUAY_Y - BOX_H) attr |= 0x20;
  oam = oam_spr(x,      y,     T_BOX,     attr, oam);
  oam = oam_spr(x + 8,  y,     T_BOX + 1, attr, oam);
  oam = oam_spr(x + 16, y,     T_BOX + 2, attr, oam);
  oam = oam_spr(x,      y + 8, T_BOX + 3, attr, oam);
  oam = oam_spr(x + 8,  y + 8, T_BOX + 4, attr, oam);
  oam = oam_spr(x + 16, y + 8, T_BOX + 5, attr, oam);
}

void draw_player(byte p) {
  byte slot, layer, pal;
  int cx, y, center;
  cur = p; pl = &players[p];
  center = CENTER[p];
  pal = p << 1;
  if (pl->crane != CR_SETTLE) {
    draw_box(center + pl->bx, pl->by, pal | (pl->count & 1));
    if (pl->crane == CR_SWING)
      oam = oam_spr(center + pl->bx - 4, pl->by - 9, T_HOOK, pal, oam);
  }
  layer = pl->count - pl->shown;
  for (slot = 0; slot < pl->shown; ++slot) {
    cx = center + pl->x[layer & (RING-1)];
    cx += sway_at(slot);
    y = slot_y(slot);
    if (pl->sink) y += BOX_H - pl->sink;
    draw_box(cx, y, pal | (layer & 1));
    ++layer;
  }
}

// At most 62 of the 64 sprites are used. The NES shows 8 per scanline, so
// swapping who goes first makes crowded lines flicker instead of vanish.
void draw_sprites(void) {
  oam = 0;
  draw_player(frame & 1);
  draw_player((frame & 1) ^ 1);
  oam_hide_rest(oam);
}

// [DIRTY FLAG] rewrite a player's score and spares only after a change
void draw_hud(void) {
  static char buf[8];
  byte p, i;
  for (p = 0; p < 2; ++p) {
    if (!players[p].hud_dirty) continue;
    players[p].hud_dirty = 0;
    buf[0] = '0' + players[p].score / 10;
    buf[1] = '0' + players[p].score % 10;
    buf[2] = T_BLANK;
    for (i = 0; i < SPARES; ++i)
      buf[3 + i] = i < players[p].spares ? T_SPARE : T_BLANK;
    vrambuf_put(NTADR_A(p * 16 + 5, 2), buf, 3 + SPARES);
  }
}

void draw_scene(void) {
  byte r;
  ppu_off();
  oam_clear();
  vram_adr(NAMETABLE_A);
  vram_fill(T_BLANK, 960);
  for (r = 0; r < 8; ++r) {               // left palette 0, right palette 1
    vram_adr(NAMETABLE_A + 0x3C0 + r * 8);
    vram_fill(0x00, 4);
    vram_fill(0x55, 4);
  }
  for (r = 8; r < 24; r += 3) {
    vram_adr(NTADR_A((r * 7) & 31, r));        vram_put(T_STAR);
    vram_adr(NTADR_A((r * 11 + 5) & 31, r));   vram_put(T_STAR);
  }
  vram_adr(NTADR_A(0, 4));   vram_fill(T_RAIL, 32);
  vram_adr(NTADR_A(0, 26));  vram_fill(T_EDGE, 32);
  vram_adr(NTADR_A(0, 27));  vram_fill(T_WALL, 32);
  vram_adr(NTADR_A(0, 28));  vram_fill(T_WATER, 64);
}

// ---------------------------------------------------------------- modes
// [STATE] title, play and game over each have their own update function

void enter_title(void) {
  mode = MODE_TITLE;
  draw_scene();
  vram_adr(NTADR_A(10, 10)); vram_write("HARBOR HOIST", 12);
  vram_adr(NTADR_A(8, 14));  vram_write("A: DROP THE BOX", 15);
  vram_adr(NTADR_A(10, 18)); vram_write("PRESS START", 11);
  ppu_on_all();
}

void init_player(byte p) {
  cur = p; pl = &players[p];
  memset(pl, 0, sizeof(Player));
  pl->count = 1;                          // the first container is free
  pl->shown = 1;
  pl->spares = SPARES;
  pl->hud_dirty = 1;
  pl->phase = p ? 128 : 0;                // the cranes mirror each other
  pl->by = SWING_Y;
  hang_box();
}

void enter_play(void) {
  mode = MODE_PLAY;
  init_player(0);
  init_player(1);
  draw_scene();
  vram_adr(NTADR_A(2, 2));  vram_write("P1", 2);
  vram_adr(NTADR_A(18, 2)); vram_write("P2", 2);
  ppu_on_all();
}

void enter_over(void) {
  const char* msg;
  byte a = players[0].spares, b = players[1].spares;
  mode = MODE_OVER;
  // both out on the same frame: the higher score decides
  if (!a && !b) { a = players[0].score; b = players[1].score; }
  if (a == b)     msg = "  DRAW GAME!  ";
  else if (a > b) msg = "PLAYER 1 WINS!";
  else            msg = "PLAYER 2 WINS!";
  vrambuf_put(NTADR_A(9, 12), msg, 14);
  vrambuf_put(NTADR_A(10, 14), "PRESS START", 11);
  push_event(EV_WIN);
}

byte start_pressed(void) {
  return (pads[0] | pads[1]) & PAD_START;
}

void mode_title(void) {
  if (start_pressed()) enter_play();
}

void mode_play(void) {
  update_player(0);
  update_player(1);
  draw_sprites();
  draw_hud();
  // checked after both updates, so neither player gets an advantage
  if (!players[0].spares || !players[1].spares) enter_over();
}

void mode_over(void) {
  if (start_pressed()) enter_play();
}

void (* const MODE_FN[])(void) = { mode_title, mode_play, mode_over };

// [GAME LOOP] one pass per video frame
void main(void) {
  REG(0x4015) = 0x0F;                     // sound channels on
  pal_all(PALETTE);
  vrambuf_clear();
  set_vram_update(updbuf);
  enter_title();
  while (1) {
    pads[0] = pad_trigger(0);
    pads[1] = pad_trigger(1);
    MODE_FN[mode]();
    play_events();
    ++frame;
    vrambuf_flush();                      // wait for vblank, upload the queue
  }
}

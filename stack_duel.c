/*
  STACK DUEL
  CS 86 Make Project

  Two players race to stack slabs. Press A to drop.
  The first player to miss loses the round. Two rounds win the match.
*/

#include <stdlib.h>
#include <string.h>

#include "neslib.h"
#include <nes.h>

#include "vrambuf.h"
//#link "vrambuf.c"

//#link "tiles.s"

/*{pal:"nes",layout:"nes"}*/
const char PALETTE[32] = {
  0x0C,0x37,0x27,0x16,   0x0C,0x3C,0x2C,0x12,
  0x0C,0x30,0x10,0x00,   0x0C,0x30,0x10,0x00,
  0x0C,0x37,0x27,0x16,   0x0C,0x3C,0x2C,0x12,
  0x0C,0x30,0x10,0x00,   0x0C,0x30,0x10,0x00,
};

// Slab tiles are split by a diagonal. The tile number holds both colors.
#define C_BG   0
#define C_TOP  1
#define C_MID  2
#define C_DARK 3
#define SLAB_TILE(upper, lower) (0x80 + (upper) * 4 + (lower))

// Screen layout, in tiles
#define HALF_W      16
#define FIRST_ROW   6
#define LAST_ROW    29
#define BASE_ROW    27
#define TOP_LIMIT   7
#define SINK_KEEP   10
#define GROUND_Y    216

// Game settings
#define START_W         8
#define RING            32
#define ROWS_PER_FRAME  2
#define ROUNDS_TO_WIN   2
#define MAX_STREAK      6
#define MAX_BOOST       5
#define MESSAGE_FRAMES  45
#define FLASH_FRAMES    6

// Game states
#define STATE_TITLE       0
#define STATE_PLAY        1
#define STATE_ROUND_OVER  2
#define STATE_MATCH_OVER  3

// Commands a person or the computer can give
#define COMMAND_NONE  0
#define COMMAND_DROP  1

typedef struct {
  byte x0[RING];
  byte w[RING];
  int layers;
  int view;
  byte mx;
  byte mw;
  sbyte dir;
  byte speed;
  byte timer;
  byte boost;
  byte dirty_lo;
  byte dirty_hi;
  byte sinking;
  byte missed;
  int score;
  byte score_changed;
  byte streak;
  byte message_timer;
  byte message_changed;
  byte flash_timer;
  byte flash_changed;
} Player;

Player players[2];
Player* pl;
byte cur;

byte state;
byte wins[2];
byte computer_plays;
byte computer_aim;
byte computer_wait;
byte pad0;
byte pad1;
word frame_count;

byte ul[HALF_W];
byte lr[HALF_W];
byte rowbuf[HALF_W];

void select_player(byte p) {
  cur = p;
  pl = &players[p];
}

// ---------------------------------------------------------------- sound

#define PULSE1_VOLUME  (*(byte*)0x4000)
#define PULSE1_SWEEP   (*(byte*)0x4001)
#define PULSE1_LOW     (*(byte*)0x4002)
#define PULSE1_HIGH    (*(byte*)0x4003)
#define PULSE2_VOLUME  (*(byte*)0x4004)
#define PULSE2_SWEEP   (*(byte*)0x4005)
#define PULSE2_LOW     (*(byte*)0x4006)
#define PULSE2_HIGH    (*(byte*)0x4007)
#define NOISE_VOLUME   (*(byte*)0x400C)
#define NOISE_PITCH    (*(byte*)0x400E)
#define NOISE_LENGTH   (*(byte*)0x400F)
#define SOUND_ENABLE   (*(byte*)0x4015)

#define SOUND_DROP     0
#define SOUND_SLICE    1
#define SOUND_PERFECT  2
#define SOUND_MISS     3
#define SOUND_WIN      4

#define MAX_SOUNDS 8

typedef struct {
  byte type;
  byte streak;
} SoundEvent;

SoundEvent sound_queue[MAX_SOUNDS];
byte sound_count;

// Smaller numbers are higher notes
const byte STREAK_NOTES[MAX_STREAK] = { 0xFD, 0xE2, 0xC9, 0xBE, 0xA9, 0x96 };

void add_sound(byte type, byte streak) {
  if (sound_count < MAX_SOUNDS) {
    sound_queue[sound_count].type = type;
    sound_queue[sound_count].streak = streak;
    sound_count++;
  }
}

void play_sounds(void) {
  byte i;
  byte type;

  for (i = 0; i < sound_count; i++) {
    type = sound_queue[i].type;

    if (type == SOUND_DROP) {
      PULSE2_VOLUME = 0x81;
      PULSE2_SWEEP = 0x08;
      PULSE2_LOW = 0x80;
      PULSE2_HIGH = 0x0A;
    } else if (type == SOUND_SLICE) {
      NOISE_VOLUME = 0x02;
      NOISE_PITCH = 0x05;
      NOISE_LENGTH = 0x08;
    } else if (type == SOUND_PERFECT) {
      PULSE1_VOLUME = 0x85;
      PULSE1_SWEEP = 0x08;
      PULSE1_LOW = STREAK_NOTES[sound_queue[i].streak - 1];
      PULSE1_HIGH = 0x08;
    } else if (type == SOUND_MISS) {
      NOISE_VOLUME = 0x08;
      NOISE_PITCH = 0x0D;
      NOISE_LENGTH = 0x08;
    } else if (type == SOUND_WIN) {
      PULSE1_VOLUME = 0x8F;
      PULSE1_SWEEP = 0x08;
      PULSE1_LOW = 0x7E;
      PULSE1_HIGH = 0x08;
    }
  }

  sound_count = 0;
}

// ---------------------------------------------------------------- falling pieces

#define MAX_PIECES 16

typedef struct {
  byte active;
  byte x;
  byte y;
  sbyte speed_x;
  byte speed_y;
  byte timer;
  byte tile;
  byte palette;
} Piece;

Piece pieces[MAX_PIECES];

void clear_pieces(void) {
  byte i;
  for (i = 0; i < MAX_PIECES; i++) {
    pieces[i].active = 0;
  }
}

void add_piece(byte x, byte y, sbyte speed_x, byte speed_y, byte tile) {
  byte i;
  Piece* piece;

  for (i = 0; i < MAX_PIECES; i++) {
    piece = &pieces[i];
    if (!piece->active) {
      piece->active = 1;
      piece->x = x;
      piece->y = y;
      piece->speed_x = speed_x;
      piece->speed_y = speed_y;
      piece->timer = 0;
      piece->tile = tile;
      piece->palette = cur;
      return;
    }
  }
}

// Turn part of the moving slab into falling pieces
void break_off(byte first_col, byte end_col, sbyte speed_x) {
  byte col;
  byte x;
  byte y;
  byte tile;
  byte speed_y;

  if (pl->layers & 1) {
    tile = SLAB_TILE(C_DARK, C_DARK);
  } else {
    tile = SLAB_TILE(C_MID, C_MID);
  }

  y = (BASE_ROW - (pl->layers - pl->view)) * 8;
  for (col = first_col; col < end_col; col++) {
    x = (cur * HALF_W + col) * 8;
    speed_y = 1 + (col & 1);
    add_piece(x, y, speed_x, speed_y, tile);
  }
}

void update_pieces(void) {
  byte i;
  Piece* piece;

  for (i = 0; i < MAX_PIECES; i++) {
    piece = &pieces[i];
    if (piece->active) {
      piece->x += piece->speed_x;
      piece->y += piece->speed_y;

      piece->timer++;
      if (piece->timer == 6) {
        piece->timer = 0;
        if (piece->speed_y < 5) {
          piece->speed_y++;
        }
      }

      if (piece->y >= GROUND_Y || piece->x < 2 || piece->x > 246) {
        piece->active = 0;
      }
    }
  }
}

void draw_pieces(void) {
  byte i;
  byte sprite = 0;
  Piece* piece;

  for (i = 0; i < MAX_PIECES; i++) {
    piece = &pieces[i];
    if (piece->active) {
      sprite = oam_spr(piece->x, piece->y, piece->tile, piece->palette, sprite);
    }
  }
  oam_hide_rest(sprite);
}

// ---------------------------------------------------------------- drawing the towers

byte ring_slot(int layer) {
  return (byte)layer % RING;
}

byte layer_row(int layer) {
  return BASE_ROW - (layer - pl->view);
}

void mark_dirty(byte lo, byte hi) {
  if (lo < FIRST_ROW) lo = FIRST_ROW;
  if (hi > LAST_ROW) hi = LAST_ROW;

  if (pl->dirty_lo > pl->dirty_hi) {
    pl->dirty_lo = lo;
    pl->dirty_hi = hi;
  } else {
    if (lo < pl->dirty_lo) pl->dirty_lo = lo;
    if (hi > pl->dirty_hi) pl->dirty_hi = hi;
  }
}

void paint_top(byte x0, byte w, byte side) {
  byte c;
  byte x1 = x0 + w;

  lr[x0] = C_TOP;
  for (c = x0 + 1; c < x1; c++) {
    ul[c] = C_TOP;
    lr[c] = C_TOP;
  }
  ul[x1] = C_TOP;
  lr[x1] = side;
}

void paint_front(byte x0, byte w, byte front, byte side) {
  byte c;
  byte x1 = x0 + w;

  for (c = x0; c < x1; c++) {
    ul[c] = front;
    lr[c] = front;
  }
  ul[x1] = side;
}

// Find a layer's position and width. Returns 0 if there is nothing to draw.
byte get_layer(int layer, byte* x0, byte* w) {
  byte slot;

  if (layer < 0 || layer > pl->layers) {
    return 0;
  }

  if (layer == pl->layers) {
    if (pl->missed) {
      return 0;
    }
    *x0 = pl->mx;
    *w = pl->mw;
  } else {
    slot = ring_slot(layer);
    *x0 = pl->x0[slot];
    *w = pl->w[slot];
  }
  return 1;
}

void build_row(byte row) {
  byte x0;
  byte w;
  byte c;
  int layer;

  memset(ul, C_BG, HALF_W);
  memset(lr, C_BG, HALF_W);

  // cc65 loses the sign if this is written as one expression
  layer = pl->view;
  layer += BASE_ROW;
  layer -= row;

  if (get_layer(layer - 1, &x0, &w)) {
    if (layer & 1) {
      paint_top(x0, w, C_DARK);
    } else {
      paint_top(x0, w, C_MID);
    }
  }

  if (get_layer(layer, &x0, &w)) {
    if (layer & 1) {
      paint_front(x0, w, C_DARK, C_MID);
    } else {
      paint_front(x0, w, C_MID, C_DARK);
    }
  } else if (layer == -1) {
    memset(ul, C_DARK, HALF_W);
    memset(lr, C_DARK, HALF_W);
  }

  for (c = 0; c < HALF_W; c++) {
    rowbuf[c] = SLAB_TILE(ul[c], lr[c]);
  }
}

void draw_dirty_rows(void) {
  byte i;

  for (i = 0; i < ROWS_PER_FRAME; i++) {
    if (pl->dirty_lo <= pl->dirty_hi) {
      build_row(pl->dirty_lo);
      vrambuf_put(NTADR_A(cur * HALF_W, pl->dirty_lo), (char*)rowbuf, HALF_W);
      pl->dirty_lo++;
    }
  }
}

// ---------------------------------------------------------------- score and messages

void draw_score(void) {
  char digits[3];
  digits[0] = '0' + pl->score / 100;
  digits[1] = '0' + pl->score / 10 % 10;
  digits[2] = '0' + pl->score % 10;
  vrambuf_put(NTADR_A(cur * HALF_W + 4, 1), digits, 3);
}

void draw_perfect_message(void) {
  char text[10];

  if (pl->message_timer > 0) {
    memcpy(text, "PERFECT X0", 10);
    text[9] = '0' + pl->streak;
  } else {
    memset(text, SLAB_TILE(C_BG, C_BG), 10);
  }
  vrambuf_put(NTADR_A(cur * HALF_W + 3, 4), text, 10);
}

void draw_flash(void) {
  byte color = cur * 4;

  if (pl->flash_timer > 0) {
    pal_col(color + 2, 0x30);
    pal_col(color + 3, 0x10);
  } else {
    pal_col(color + 2, PALETTE[color + 2]);
    pal_col(color + 3, PALETTE[color + 3]);
  }
}

// Draw one changed item for the current player. Returns 1 if it drew something.
byte draw_hud_change(void) {
  if (pl->score_changed) {
    pl->score_changed = 0;
    draw_score();
    return 1;
  }
  if (pl->message_changed) {
    pl->message_changed = 0;
    draw_perfect_message();
    return 1;
  }
  if (pl->flash_changed) {
    pl->flash_changed = 0;
    draw_flash();
    return 1;
  }
  return 0;
}

void update_message_timers(void) {
  if (pl->message_timer > 0) {
    pl->message_timer--;
    if (pl->message_timer == 0) {
      pl->message_changed = 1;
    }
  }
  if (pl->flash_timer > 0) {
    pl->flash_timer--;
    if (pl->flash_timer == 0) {
      pl->flash_changed = 1;
    }
  }
}

// The NES has little time to draw between frames, so each player's side
// updates either one HUD item or its tower rows, not both.
void draw_changes(void) {
  byte p;

  for (p = 0; p < 2; p++) {
    select_player(p);
    if (!draw_hud_change()) {
      draw_dirty_rows();
    }
    update_message_timers();
  }

  update_pieces();
  draw_pieces();
}

// ---------------------------------------------------------------- computer player

void choose_computer_aim(void) {
  byte target = pl->x0[ring_slot(pl->layers - 1)];
  byte last_x = HALF_W - 1 - pl->mw;
  byte luck = rand8();

  computer_aim = target;
  if (luck < 70) {
    computer_aim = target + 1;
  } else if (luck < 140 && target > 0) {
    computer_aim = target - 1;
  }

  if (computer_aim > last_x) {
    computer_aim = last_x;
  }
  computer_wait = 20;
}

byte get_computer_command(void) {
  if (computer_wait > 0) {
    computer_wait--;
    return COMMAND_NONE;
  }
  if (pl->mx == computer_aim) {
    return COMMAND_DROP;
  }
  return COMMAND_NONE;
}

byte get_person_command(byte pad) {
  if (pad & PAD_A) {
    return COMMAND_DROP;
  }
  return COMMAND_NONE;
}

// ---------------------------------------------------------------- gameplay

void spawn_slab(void) {
  pl->mw = pl->w[ring_slot(pl->layers - 1)];

  if (pl->layers & 1) {
    pl->mx = 0;
    pl->dir = 1;
  } else {
    pl->mx = HALF_W - 1 - pl->mw;
    pl->dir = -1;
  }

  if (pl->layers < 40) {
    pl->speed = 8 - pl->layers / 8;
  } else {
    pl->speed = 3;
  }

  if (pl->boost > 0) {
    pl->boost--;
    if (pl->speed > 4) {
      pl->speed -= 3;
    } else {
      pl->speed = 2;
    }
  }
  pl->timer = pl->speed;

  if (layer_row(pl->layers) - 1 < TOP_LIMIT) {
    pl->view = pl->layers - SINK_KEEP;
    pl->sinking = 1;
    mark_dirty(FIRST_ROW, LAST_ROW);
  }

  if (computer_plays && cur == 1) {
    choose_computer_aim();
  }
}

void perfect_drop(void) {
  Player* opponent = &players[1 - cur];

  if (pl->streak < MAX_STREAK) {
    pl->streak++;
  }

  opponent->boost += pl->streak;
  if (opponent->boost > MAX_BOOST) {
    opponent->boost = MAX_BOOST;
  }

  pl->message_timer = MESSAGE_FRAMES;
  pl->message_changed = 1;
  pl->flash_timer = FLASH_FRAMES;
  pl->flash_changed = 1;
  add_sound(SOUND_PERFECT, pl->streak);
}

void miss(void) {
  byte row = layer_row(pl->layers);

  break_off(pl->mx, pl->mx + pl->mw, pl->dir);
  pl->missed = 1;
  mark_dirty(row - 1, row);
  add_sound(SOUND_MISS, 0);
}

void drop_slab(void) {
  byte slot = ring_slot(pl->layers - 1);
  byte below_left = pl->x0[slot];
  byte below_right = below_left + pl->w[slot];
  byte slab_left = pl->mx;
  byte slab_right = pl->mx + pl->mw;
  byte left = slab_left;
  byte right = slab_right;
  byte row;

  if (below_left > left) left = below_left;
  if (below_right < right) right = below_right;

  add_sound(SOUND_DROP, 0);

  if (right <= left) {
    miss();
    return;
  }

  if (slab_left == below_left) {
    perfect_drop();
  } else {
    pl->streak = 0;
    break_off(slab_left, left, -1);
    break_off(right, slab_right, 1);
    add_sound(SOUND_SLICE, 0);
  }

  slot = ring_slot(pl->layers);
  pl->x0[slot] = left;
  pl->w[slot] = right - left;
  pl->layers++;

  if (pl->score < 999) {
    pl->score++;
    pl->score_changed = 1;
  }

  spawn_slab();
  row = layer_row(pl->layers);
  mark_dirty(row - 1, row + 1);
}

void move_slab(void) {
  byte row;

  pl->timer--;
  if (pl->timer > 0) {
    return;
  }
  pl->timer = pl->speed;

  if (pl->dir > 0 && pl->mx + pl->mw >= HALF_W - 1) pl->dir = -1;
  if (pl->dir < 0 && pl->mx == 0) pl->dir = 1;
  pl->mx += pl->dir;

  row = layer_row(pl->layers);
  mark_dirty(row - 1, row);
}

void update_player(byte p, byte pad) {
  byte command;
  select_player(p);

  // Wait for the tower to finish sinking
  if (pl->sinking) {
    if (pl->dirty_lo <= pl->dirty_hi) {
      return;
    }
    pl->sinking = 0;
  }

  if (computer_plays && p == 1) {
    command = get_computer_command();
  } else {
    command = get_person_command(pad);
  }

  if (command == COMMAND_DROP) {
    drop_slab();
  } else {
    move_slab();
  }
}

// ---------------------------------------------------------------- screens

void clear_screen(void) {
  byte r;

  ppu_off();
  vrambuf_clear();
  oam_clear();
  clear_pieces();
  pal_all(PALETTE);

  vram_adr(NAMETABLE_A);
  vram_fill(SLAB_TILE(C_BG, C_BG), 960);

  // Left half uses palette 0, right half uses palette 1
  for (r = 0; r < 8; r++) {
    vram_fill(0x00, 4);
    vram_fill(0x55, 4);
  }
}

void show_title(void) {
  byte r;

  state = STATE_TITLE;
  computer_plays = 1;
  clear_screen();

  vram_adr(NTADR_A(11, 7));
  vram_write("STACK DUEL", 10);
  vram_adr(NTADR_A(11, 12));
  vram_write("1 PLAYER", 8);
  vram_adr(NTADR_A(11, 14));
  vram_write("2 PLAYERS", 9);
  vram_adr(NTADR_A(9, 12));
  vram_write("-", 1);
  vram_adr(NTADR_A(10, 18));
  vram_write("PRESS START", 11);

  // A small tower on each side
  for (r = 22; r < 28; r++) {
    vram_adr(NTADR_A(4, r));
    vram_fill(SLAB_TILE(C_MID + (r & 1), C_MID + (r & 1)), 8);
    vram_adr(NTADR_A(20, r));
    vram_fill(SLAB_TILE(C_MID + (r & 1), C_MID + (r & 1)), 8);
  }

  ppu_on_all();
}

void init_player(byte p) {
  select_player(p);
  memset(pl, 0, sizeof(Player));
  pl->x0[0] = (HALF_W - START_W) / 2 - 1;
  pl->w[0] = START_W;
  pl->layers = 1;
  pl->dirty_lo = 1;
  pl->dirty_hi = 0;
  spawn_slab();
}

void start_round(void) {
  byte p;
  byte r;

  state = STATE_PLAY;
  init_player(0);
  init_player(1);
  clear_screen();

  for (p = 0; p < 2; p++) {
    select_player(p);

    vram_adr(NTADR_A(p * HALF_W + 1, 1));
    if (p == 0) {
      vram_write("P1 000 WINS ", 12);
    } else {
      vram_write("P2 000 WINS ", 12);
    }
    vram_put('0' + wins[p]);

    for (r = FIRST_ROW; r <= LAST_ROW; r++) {
      build_row(r);
      vram_adr(NTADR_A(p * HALF_W, r));
      vram_write(rowbuf, HALF_W);
    }
  }

  ppu_on_all();
}

void start_match(void) {
  wins[0] = 0;
  wins[1] = 0;
  set_rand(frame_count + 1);
  start_round();
}

void end_round(void) {
  byte winner;
  char digit;

  // Clear the perfect messages to make room for the result
  players[0].message_timer = 0;
  players[0].message_changed = 1;
  players[1].message_timer = 0;
  players[1].message_changed = 1;

  // If both players miss on the same frame, the higher score wins
  if (players[0].missed && players[1].missed) {
    if (players[0].score == players[1].score) {
      state = STATE_ROUND_OVER;
      vrambuf_put(NTADR_A(9, 3), "ROUND IS A TIE", 14);
      vrambuf_put(NTADR_A(10, 5), "PRESS START", 11);
      return;
    }
    if (players[0].score > players[1].score) {
      winner = 0;
    } else {
      winner = 1;
    }
  } else if (players[0].missed) {
    winner = 1;
  } else {
    winner = 0;
  }

  wins[winner]++;
  digit = '0' + wins[winner];
  vrambuf_put(NTADR_A(winner * HALF_W + 13, 1), &digit, 1);

  if (wins[winner] == ROUNDS_TO_WIN) {
    state = STATE_MATCH_OVER;
    add_sound(SOUND_WIN, 0);
    if (winner == 0) {
      vrambuf_put(NTADR_A(9, 3), "PLAYER 1 WINS!", 14);
    } else if (computer_plays) {
      vrambuf_put(NTADR_A(9, 3), "COMPUTER WINS!", 14);
    } else {
      vrambuf_put(NTADR_A(9, 3), "PLAYER 2 WINS!", 14);
    }
  } else {
    state = STATE_ROUND_OVER;
    if (winner == 0) {
      vrambuf_put(NTADR_A(9, 3), "ROUND TO P1", 11);
    } else {
      vrambuf_put(NTADR_A(9, 3), "ROUND TO P2", 11);
    }
  }
  vrambuf_put(NTADR_A(10, 5), "PRESS START", 11);
}

// ---------------------------------------------------------------- game states

byte start_pressed(void) {
  return (pad0 | pad1) & PAD_START;
}

void update_title(void) {
  if (pad0 & (PAD_UP | PAD_DOWN | PAD_SELECT)) {
    computer_plays = !computer_plays;
    if (computer_plays) {
      vrambuf_put(NTADR_A(9, 12), "-", 1);
      vrambuf_put(NTADR_A(9, 14), " ", 1);
    } else {
      vrambuf_put(NTADR_A(9, 12), " ", 1);
      vrambuf_put(NTADR_A(9, 14), "-", 1);
    }
  }

  if (start_pressed()) {
    start_match();
  }
}

void update_play(void) {
  update_player(0, pad0);
  update_player(1, pad1);

  if (players[0].missed || players[1].missed) {
    end_round();
  } else {
    draw_changes();
  }
}

void update_round_over(void) {
  if (start_pressed()) {
    start_round();
  } else {
    draw_changes();
  }
}

void update_match_over(void) {
  if (start_pressed()) {
    show_title();
  } else {
    draw_changes();
  }
}

void main(void) {
  SOUND_ENABLE = 0x0F;
  vrambuf_clear();
  set_vram_update(updbuf);
  show_title();

  while (1) {
    pad0 = pad_trigger(0);
    pad1 = pad_trigger(1);
    frame_count++;

    if (state == STATE_TITLE) {
      update_title();
    } else if (state == STATE_PLAY) {
      update_play();
    } else if (state == STATE_ROUND_OVER) {
      update_round_over();
    } else if (state == STATE_MATCH_OVER) {
      update_match_over();
    }

    play_sounds();
    vrambuf_flush();
  }
}

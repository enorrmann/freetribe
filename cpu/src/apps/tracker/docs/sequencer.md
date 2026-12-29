# Sequencer

The engine layer (`engine/`) turns time into events and events into MIDI. It is
split into three small modules so each has a single reason to change.

```
tick (ms) ──► transport ──(row due?)──► sequencer ──► note_router ──► MIDI
                                          │
                                          └──► t_seq_event ─► listener (app)
```

## Transport (`transport.c`)

The transport owns *time only*.

- **State**: `STOPPED`, `PLAYING`, `PAUSED`.
- **Position**: `order_index` (position in the song order) and `row` (row in
  the current pattern).
- **Tempo**: `tick_period` milliseconds per row, computed as

  ```
  tick_period = 60000 / (bpm * ROWS_PER_BEAT)
  ```

  with `ROWS_PER_BEAT = 4` (sixteenth-note grid).

- `transport_tick(ms)` accumulates milliseconds and returns `true` when a row is
  due. It subtracts `tick_period` rather than resetting to zero, so the
  remainder carries over and the tempo does not drift.
- `transport_next_row()` advances the row and wraps to the next order entry, and
  to the start of the song when the order list ends.

The transport does not know anything about notes. It reports "there is a row".

## Sequencer (`sequencer.c`)

The sequencer decodes the current row.

```c
typedef struct {
    e_seq_event_type type;   // ROW / NOTE_ON / NOTE_OFF / NOTE_CUT / STOP
    uint8_t order_index;
    uint8_t pattern;
    uint8_t row;
    uint8_t channel;
    uint8_t value;
} t_seq_event;
```

On each due row it:

1. caches the playing order, pattern and row (for the playhead),
2. emits a `ROW` event,
3. for every channel, reads the cell and:
   - `NOTE_OFF`  → release the channel's note, emit `NOTE_OFF`,
   - `NOTE_CUT`  → cut the channel's note, emit `NOTE_CUT`,
   - pitch       → inherit missing instrument/volume from the channel state,
                   start the note, emit `NOTE_ON`,
   - empty       → nothing.

Events are handed to a single listener registered with
`sequencer_set_listener()`. The application uses this to raise a redraw when the
playhead is visible.

`sequencer_preview()` auditions a single cell for edit-time feedback without
starting the transport.

## Note router (`note_router.c`)

The router is the only code that talks MIDI.

```c
typedef struct {
    uint8_t note, velocity, gate_remaining;
    bool active;
} t_router_channel;   // one per channel
```

- `router_note_on()` releases any note already sounding on the channel, then
  sends `ft_send_note_on`. A gate of `0xFF` means legato (sustain until
  replaced); any other value is a row countdown.
- `router_advance_row()` counts gates down by one row and releases the notes
  that reach zero.
- `router_note_off()` / `router_note_cut()` send `ft_send_note_off` (velocity
  0x40 for a release, 0 for a cut).
- `router_all_notes_off()` is called on stop to avoid stuck notes.

Channel mapping: tracker channel *n* maps to MIDI channel *n* + `MIDI_CHANNEL_BASE`
(currently 0, i.e. channels 1–16).

## Timing walkthrough

```
bpm = 120, ROWS_PER_BEAT = 4
tick_period = 60000 / (120 * 4) = 125 ms per row
                ↓ every 125 ms
SEQ_EVENT_ROW(row N) → note events for row N → router sends MIDI
                ↓
transport_next_row() advances to N+1
```

## Implemented Effects

Effects are decoded in `_process_channel()` in `sequencer.c` and execute on every row, with or without a new note pitch:

| Command (`fxx`) | Name | Parameter (`fxx_data`) | Behavior |
|-----------------|------|------------------------|----------|
| `0x0F` | Set BPM | `20`..`0xFF` (clamped 20..400) | Sets song tempo and transport period immediately. |
| `0x0C` | Set Volume | `0x00`..`0x7F` (0..127) | Overrides channel velocity/volume state. |
| `0x0B` | Send MIDI CC | `0x00`..`0x7F` (CC Index) | Emits standard MIDI CC on the channel using the cell or channel volume. |
| `0x0D` | Cut Note | ignored | Cuts the currently sounding note on the channel immediately. |

Additional effects can be added directly to the switch statement in `_process_channel()`.

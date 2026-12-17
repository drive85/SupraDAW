# Supra DAW vs FL Studio — basic feature gap list

**Date:** 2026-12-13 · **Scope:** basics only (not plugins/mixing deep dives)

## We have (working)

| Area | Supra |
|------|--------|
| Transport | Play / Stop / Record, Space |
| BPM | 40–240 |
| Patterns | 8 slots, switcher, clear |
| Step sequencer | 5 drum pads × 16 steps + instrument rows |
| Piano roll | Notes in pattern, draw/resize/delete |
| Instruments | 3x Osc (per-osc wave/level/octave), add/remove |
| Keyboard piano | FL typing layout |
| Playlist | Audio clips: move, resize, slice, delete |
| MIDI clips | Paste pattern → 1 clip; move/delete; plays in SONG |
| Playback modes | **PAT** (loop pattern) / **SONG** (playlist) |
| Mixer | Per-track volume/pan/mute/solo/arm, master, drum vol |
| Tools | SEL / PNT / DEL / RSL / SLC · right-click deletes |
| Focus LED | Channel select (drums + instruments) |
| Record | Mic → track; MIDI → pattern or playlist |
| Save | `.supradaw` v6 |
| Kits | 5 kits, load WAV per pad |

## Missing vs FL — **basic** tier (do next)

| # | Feature | Why it matters | Effort |
|---|---------|----------------|--------|
| 1 | **Multiple clips per track** (playlist is 1 clip/track today) | FL arranges many patterns along one lane | M |
| 2 | **Pattern clips in playlist** (place Pat 1, Pat 2… as blocks) | Core FL song-building; we only have raw MIDI paste | M |
| 3 | **Undo / Redo** | Essential for edit loops | M |
| 4 | **Loop region** (song start–end markers) | FL loop bar | S |
| 5 | **Metronome** | Recording timing | S |
| 6 | **Tempo automation / project length UI** | Show bars clearly | S |
| 7 | **Copy / paste / duplicate clip** (Ctrl+C/V) | Faster than re-paste pattern | S |
| 8 | **Snap settings** (none / 1/2 / 1/4 / 1/16) | Align edits | S |
| 9 | **Multiple instruments types** (sampler, 3x Osc variants) | FL channel rack diversity | L |
| 10 | **Per-note volume/length in step view** | We have velocity only in roll | S |
| 11 | **Playlist zoom** (horizontal scale) | Long songs | S |
| 12 | **Audio clip fade in/out handles** | Polished edits | M |
| 13 | **Mixer FX slots** (reverb/delay send) | Basic glue | L |
| 14 | **Export stems + master** | We have master WAV only | M |
| 15 | **Mobile-friendly / touch** | N/A for now | — |

## Missing — FL “power” tier (later)

- Piano roll: scales, chords, strum, slide, articulation
- Playlist: automation clips, time stretch, slip edit
- Channel rack: per-channel choke groups, MIDI out
- Plugin host (VST) — out of scope by design (see engine.h rules)
- Audio clip warping, sidechain, limiter on master
- Multi-out recording, overdub without replace
- Mixer: per-track FX chains, soft clipper UI

## Recommended order (basic → useful)

1. ✅ Multi-paste fix · PAT/SONG toggle *(done this session)*
2. Loop region + metronome  
3. Undo/redo  
4. Multi-clip tracks + pattern blocks in playlist  
5. Snap + copy/paste clip  
6. Playlist zoom  
7. Stems export  

## Notes

- **Pattern vs Song (done):** PAT loops 1 bar of the step grid; SONG plays audio + MIDI clips (no double-trigger with steps).
- **Paste (done):** one click → **one** MIDI clip; paste at same position **replaces** (no stacking).
- Engine still monophonic per instrument, no VST — by design (engine.h standard).

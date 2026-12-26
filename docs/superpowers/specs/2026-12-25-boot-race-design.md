# The boot race: a 60-second 4K film for the JES-68K

Status: finished and published on 2026-12-26: https://youtu.be/dPMDUrxgN08 and https://jes.quest/jes68k/
Sample frame: `2026-12-25-boot-race-frame.png` (51 seconds into the race)

Corrected the same day: the first version showed NetBSD, OpenBSD and SunOS with shortened start-ups. Now every system runs
its full start-up scripts with its usual services, so NetBSD is last instead of OpenBSD, and Linux is ready before SunOS.

## Idea
All eight systems start at the same moment on one split screen, with a running clock. Each one lights up when you could
start using it. The calculator wins at once. NetBSD arrives last, long after everyone else has gone home.

**Why:** the site says "eight 68K worlds" but never shows them together, and the commercial shows the Mac only in a self-test.
A race makes people watch to the end. **After watching, they should** click through and boot one themselves.

## What happens

| Film time | On screen | Clock |
|---|---|---|
| 0-5 s | Dark room, the front lights of the machine come on one by one (the board has no power switch). "One machine. Eight worlds." | 0:00 |
| 5-20 s | Real time. Calculator (0.15 s), Genesis (1.9), Amiga (4.4) | 0:00-0:15 |
| 20-30.7 s | Four times as fast. Linux (19.6), SunOS (29.8), then the Mac smiles and reaches its desktop (54.1) | 0:15-0:58 |
| 30.7-48 s | 32 times as fast. OpenBSD (252.2), then only NetBSD is left, scrolling (610.4) | 0:58-10:10 |
| 48-52 s | NetBSD has finished. All eight tiles are alive | stopped |
| 52-60 s | Order of finish, then "Boot one yourself: jes68k.jes.quest" | - |

Speeding up is always shown on screen ("4x", "32x"), and the clock keeps showing the true time.

## Sound
The sound carries it, as with the games you remember. An original chip tune gains one instrument each time a system finishes,
so all eight play together only at the end. Every finish gets its own short sound. No Apple startup chime: it is a trademark.

## Rules
- Real emulator footage, never mocked up. Two small lines on screen throughout: "JES-68K emulator, own clock speeds, full
  start-up scripts. No hardware built yet." and "The calculator, the small Linux and the AROS start-up disk are our own."
- The clock starts with the kernel, the emulated disk has no delays, and each Unix system has been started once before.
  In SunOS only the steps for a separate /usr partition and for the NIS network directory are left out.
- The calculator is our own small program, not Texas Instruments software, so its tile says "JES CALCULATOR". It works out the
  two sums on its opening screen itself. (Corrected on 2026-12-26: before, the answers were stored text under a TI name.)
- Clock speeds: calculator 12 MHz, Genesis 7.67 MHz, all others 25 MHz.
- Finish line: the first moment you could type or click. The times are measured again for the final film.
- The only Genesis game shown is Miniplanets (clear open licence).
- Not a claim that one system is better than another. They do very different amounts of work while starting.

## Ways to make it
1. **Flat split screen (my pick).** All eight always visible, sharp, no 3D work.
2. **Eight 3D televisions in a dark room.** More mood and it matches the commercial, but small, blurry text and long renders.
3. **One full screen at a time.** Easiest to read, but it is no longer a race.

## Deliverables
A 3840x2160 master at 60 frames per second for YouTube, a smaller web version and a still picture for the JES-68K page, above
the commercial.

## Not in this film
Real hardware, a gameplay reel, Old Towers.

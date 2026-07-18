# Pthread Adventurer

A terminal-based dungeon game where every moving object — the walls, the gold — runs on its own thread. I built this to actually get my hands dirty with concurrency instead of just reading about race conditions and mutexes in a textbook.

## What's going on

You control an adventurer (`0`) dropped in the middle of a dungeon. Six walls sweep left and right across the screen on independent timers, and six gold shards drift around at random. Touch a wall and it's game over. Collect every shard and you win. Everything else in the dungeon keeps moving in parallel while you're deciding your next step — nothing pauses for you.

## The concurrency part

This is the part I actually cared about. Every wall and every shard runs on its own pthread, each looping on its own timer and mutating shared game state. That raises the usual problems:

- shared position data needs to be protected so two threads don't stomp on each other mid-update
- the render loop has to draw a consistent snapshot of the board even while other threads are mid-write
- keyboard input has to interrupt cleanly without leaving stray characters on the terminal or blocking a thread

None of this is exotic — it comes down to a handful of mutexes and careful ordering — but getting it to actually *feel* smooth, and stay smooth under different timings, took more iteration than I expected going in.

## Controls

- `W` `A` `S` `D` — move up / left / down / right
- `Q` — quit

## Build & run

```bash
g++ -std=c++17 -pthread -o adventurer main.cpp
./adventurer
```

## What I'd change next

The thread-per-object model works fine at this scale but doesn't scale — a thread pool would be the obvious next step if I added more moving pieces. I'd also like to swap the raw terminal cursor control for something like ncurses.

---

Built as a hands-on way to actually internalize POSIX threads, shared-state synchronization, and the gap between "I understand mutexes" and "I can ship something that doesn't race."

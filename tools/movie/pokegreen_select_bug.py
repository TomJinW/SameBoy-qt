#!/usr/bin/env python3
"""Pocket Monsters Green (CHS, the pokeg1jpn pokegreenCHS build): a new game to
the Hall of Fame with the Japanese Red/Green select glitch, as a SameBoy Qt
movie.

    python3 tools/movie/pokegreen_select_bug.py pokegreen.gb [out.sbmovie]

Route (Glitch City, "Dokokashira door glitch", Method #3):
  1. New game. Take the Potion from the bedroom PC (item 1), get a starter,
     fight the rival normally, get Oak's Parcel at the Viridian Mart (item 2).
  2. In the bag, press SELECT on item 2 and leave with B, B: Japanese Red/Green
     keep wMenuItemToSwap = 2 outside battle.
  3. On the last grass tile of Route 1, a wild battle: POKeMON, A on mon 1
     (it is swapped with the missing mon 2 and the party list loses its end
     marker), back, open the FIGHT screen once, back, RUN.
  4. Into Pallet Town and Oak's Lab. Every 4 steps the poison routine of the
     phantom party lowers $D335, the destination map of the lab's right exit
     mat ($FF, "last map"), by one. 137 ticks ($FF - 137 = $76) later, step
     onto the right exit mat and press down: HALL_OF_FAME.
  5. Hall of Fame, credits, THE END.

No debug-build feature is used (no Up instant faint, no B to skip events, no
Red's room debug door); battles are fought or fled normally.

Each script step reads game RAM (pokegreen.sym addresses), so the inputs
follow the game rather than fixed timings. Where randomness matters (the wild
encounter) the script tries short waits from a checkpoint and keeps the first
that works; the finished movie is then replayed from its start state in a fresh
core to check it reaches THE END.
"""
import sys
from collections import deque
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from sbmovie import Core, read_movie  # noqa: E402

# RAM (pokegreen.sym; identical in the Japanese layout and the debug build)
wTileMap, wOverworldMap = 0xc3a0, 0xc6e8
wSpriteStateData1, wSpriteStateData2 = 0xc100, 0xc200
wMenuItemToSwap, wJoyIgnore, wWalkCounter = 0xcc35, 0xcd66, 0xcfac
wEnemyMonHP, wIsInBattle = 0xcfcd, 0xd034
wPartyCount, wPartySpecies = 0xd123, 0xd124
wNumBagItems = 0xd2a1
wCurMap, wYCoord, wXCoord = 0xd2dd, 0xd2e0, 0xd2e1
wCurMapHeight, wCurMapWidth = 0xd2e7, 0xd2e8
wNumberOfWarps, wWarpEntries = 0xd32d, 0xd32e
wTilesetBank, wTilesetBlocksPtr, wTilesetCollisionPtr = 0xd4aa, 0xd4ab, 0xd4af
WARP1_MAP = wWarpEntries + 4 + 3  # $D335: destination map of warp entry 1

PALLET_TOWN, VIRIDIAN_CITY, ROUTE_1 = 0x00, 0x01, 0x0c
REDS_HOUSE_1F, REDS_HOUSE_2F, OAKS_LAB, VIRIDIAN_MART = 0x25, 0x26, 0x28, 0x2a
HALL_OF_FAME = 0x76
OAKS_PARCEL = 0x46

DIRS = {'up': (-1, 0), 'down': (1, 0), 'left': (0, -1), 'right': (0, 1)}
# data/tilesets/ledge_tiles.asm: direction, tile stood on, ledge tile
LEDGES = [('down', 0x2c, 0x37), ('down', 0x39, 0x36), ('down', 0x39, 0x37),
          ('left', 0x2c, 0x27), ('left', 0x39, 0x27),
          ('right', 0x2c, 0x0d), ('right', 0x2c, 0x1d), ('right', 0x39, 0x0d)]


class Route:
    def __init__(self, rom):
        self.c = Core(rom)
        self.rom = self.c.rom

    # ---- basics ----
    def pos(self):
        c = self.c
        return c[wYCoord], c[wXCoord]

    def say(self, text):
        c = self.c
        print(f'[{len(c.inputs):6d}] map {c[wCurMap]:02x} {self.pos()} {text}', flush=True)

    def settle(self, limit=600):
        """Waits until the player can move: no walking, no ignored keys and the
        same position for 40 frames (a door's automatic step out included)."""
        c, quiet, last = self.c, 0, None
        for _ in range(limit):
            here = (c[wCurMap], self.pos())
            quiet = quiet + 1 if c[wWalkCounter] == 0 and c[wJoyIgnore] == 0 and here == last else 0
            last = here
            if quiet >= 40:
                return
            c.frame(0)
        raise TimeoutError('the player did not get control back')

    def textbox(self):
        return self.c[wTileMap + 12 * 20] == 0x79

    def step(self, direction):
        """One tile. Returns 'warp' on a map change, False if blocked."""
        c = self.c
        start, area = self.pos(), c[wCurMap]
        try:
            c.run_until(lambda: self.pos() != start or c[wCurMap] != area, 90, direction)
            c.run_until(lambda: c[wWalkCounter] == 0, 40)
        except TimeoutError:
            return False
        warps = {(c[wWarpEntries + 4 * i], c[wWarpEntries + 4 * i + 1]) for i in range(c[wNumberOfWarps])}
        if c[wCurMap] == area and self.pos() in warps:
            # A door warps a few frames after the step ends (an exit mat waits for a press).
            try:
                c.run_until(lambda: c[wCurMap] != area, 120)
            except TimeoutError:
                pass
        if c[wCurMap] != area:
            self.settle()
            return 'warp'
        return True

    def pstep(self, direction):
        """A step that first dismisses a message box in the way (the phantom
        party's poison 'fainted' message)."""
        for _ in range(6):
            result = self.step(direction)
            if result:
                return result
            for _ in range(10):
                if not self.textbox():
                    break
                self.c.press('a')
                self.c.run(20)
            self.settle()
        raise RuntimeError(f'stuck at {self.pos()}')

    def mash_until(self, condition, limit=200, every=20):
        for _ in range(limit):
            if condition():
                return
            self.c.press('a')
            self.c.run(every)
        raise TimeoutError('condition not reached while pressing A')

    def until_control(self, limit=200):
        c = self.c
        for _ in range(limit):
            if c[wJoyIgnore] == 0 and c[wIsInBattle] == 0 and not self.textbox():
                c.run(30)
                if c[wJoyIgnore] == 0 and c[wIsInBattle] == 0 and not self.textbox():
                    return
            c.press('a')
            c.run(20)
        raise TimeoutError('no control')

    # ---- whole-map path finding ----
    def rom_byte(self, bank, address):
        return self.rom[address] if address < 0x4000 else self.rom[bank * 0x4000 + address - 0x4000]

    def collision(self):
        c, tiles = self.c, set()
        pointer = c.word(wTilesetCollisionPtr)
        while c[pointer] != 0xff and len(tiles) < 64:
            tiles.add(c[pointer])
            pointer += 1
        return tiles

    def grid(self):
        """Collision tile of every map cell (the bottom-left tile of its 2x2 tiles)."""
        c = self.c
        width, height = c[wCurMapWidth], c[wCurMapHeight]
        bank, blocks = c[wTilesetBank], c.word(wTilesetBlocksPtr)
        cells = {}
        for by in range(height):
            for bx in range(width):
                block = c[wOverworldMap + (by + 3) * (width + 6) + bx + 3]
                for qy in range(2):
                    for qx in range(2):
                        cells[(by * 2 + qy, bx * 2 + qx)] = self.rom_byte(
                            bank, blocks + block * 16 + (qy * 2 + 1) * 4 + qx * 2)
        return cells

    def sprites(self):
        c, found = self.c, set()
        for i in range(1, 16):
            if c[wSpriteStateData1 + i * 16]:
                found.add((c[wSpriteStateData2 + i * 16 + 4] - 4, c[wSpriteStateData2 + i * 16 + 5] - 4))
        return found

    def path(self, target, blocked=()):
        cells, walkable = self.grid(), self.collision()
        avoid = self.sprites() | set(blocked)
        start = self.pos()
        previous, queue = {start: None}, deque([start])
        while queue:
            here = queue.popleft()
            if here == target:
                break
            for direction, (dy, dx) in DIRS.items():
                there = (here[0] + dy, here[1] + dx)
                if there not in cells:
                    continue
                landing = None
                if there == target or (cells[there] in walkable and there not in avoid):
                    landing = there
                else:
                    for ledge_direction, stand, ledge in LEDGES:
                        beyond = (there[0] + dy, there[1] + dx)
                        if (ledge_direction == direction and cells[here] == stand
                                and cells[there] == ledge and cells.get(beyond) in walkable):
                            landing = beyond
                if landing and landing not in previous:
                    previous[landing] = (here, direction)
                    queue.append(landing)
        if target not in previous:
            raise RuntimeError(f'no path from {start} to {target}')
        steps, point = [], target
        while previous[point]:
            point, direction = previous[point]
            steps.append(direction)
        return steps[::-1]

    def walk_to(self, target, stop_on_battle=False):
        """Walks to target, re-planning around anything that blocks; returns
        'warp' on a map change, 'battle' on a wild battle (if asked)."""
        c, blocked, area = self.c, [], self.c[wCurMap]
        for _ in range(400):
            if self.pos() == target:
                return True
            direction = self.path(target, blocked)[0]
            here = self.pos()
            result = self.step(direction)
            if c[wIsInBattle]:
                if stop_on_battle:
                    return 'battle'
                self.run_from_battle()
                continue
            if result is False and self.textbox():   # a poison message, not a wall
                while self.textbox():
                    c.press('a'); c.run(20)
                self.settle()
                continue
            if result is False:
                dy, dx = DIRS[direction]
                blocked.append((here[0] + dy, here[1] + dx))
                continue
            if result == 'warp' or c[wCurMap] != area:
                return 'warp'
        raise RuntimeError('walk limit')

    def enter(self, door, direction):
        """Walks next to a door, then steps through it in direction."""
        dy, dx = DIRS[direction]
        if self.walk_to((door[0] - dy, door[1] - dx)) == 'warp':
            raise RuntimeError('left the map early')
        if self.pstep(direction) != 'warp':
            raise RuntimeError(f'no warp at {door}')

    def face(self, direction):
        self.c.run(3, direction)
        self.c.run(8)

    # ---- battles (never the Up key while a turn can run) ----
    def battle_menu(self):
        return self.c[wTileMap + 14 * 20 + 9] == 0xed  # cursor on FIGHT

    def wait_battle_menu(self):
        c = self.c
        for _ in range(80):
            if self.battle_menu():
                break
            c.run(39)
            if self.battle_menu():
                break
            c.press('a', hold=1, release=0)
        else:
            raise TimeoutError('no battle menu')
        c.run(20)

    def fight(self):
        """FIGHT with the first move until the battle ends."""
        for _ in range(300):
            if self.c[wIsInBattle] == 0:
                return
            self.c.press('a')
            self.c.run(15)
        raise TimeoutError('battle did not end')

    def run_from_battle(self):
        c = self.c
        self.wait_battle_menu()
        c.press('down'); c.run(10); c.press('right'); c.run(10); c.press('a'); c.run(120)
        for _ in range(20):
            if not c[wIsInBattle]:
                break
            c.press('a'); c.run(30)
        self.settle()

    def select_glitch_battle(self):
        c = self.c
        self.wait_battle_menu()
        c.press('down'); c.run(10); c.press('a'); c.run(80)   # POKeMON
        c.press('a'); c.run(80)                               # mon 1 <-> missing mon 2
        if c[wPartySpecies] != 0xff:
            raise RuntimeError('the party swap did not happen')
        c.press('b'); c.run(80)
        c.press('up'); c.run(10); c.press('a'); c.run(40)     # cursor to FIGHT, open it
        c.press('b'); c.run(40)
        c.press('down'); c.run(10); c.press('right'); c.run(10); c.press('a'); c.run(120)  # RUN
        for _ in range(20):
            if not c[wIsInBattle]:
                break
            c.press('a'); c.run(30)
        self.settle()

    # ---- the route ----
    def new_game(self):
        c = self.c
        for _ in range(12):            # intro, title screen
            c.run(60)
            c.press('start')
        c.run(60)
        c.press('a')                   # 从头开始 (new game)
        c.run(60)
        # Oak's speech; A also picks the names. wCurMap already reads the
        # bedroom during the speech; the player's sprite appears only in the room.
        for _ in range(200):
            if c[wSpriteStateData1]:
                break
            c.press('a')
            c.run(30)
        else:
            raise TimeoutError('the intro did not end')
        c.run(60)
        for _ in range(10):                    # a last A may have looked at the Famicom
            if not self.textbox():
                break
            c.press('a')
            c.run(30)
        self.settle()
        if c[wCurMap] != REDS_HOUSE_2F or self.textbox():
            raise RuntimeError('not in the bedroom after the intro')
        self.say('bedroom')

    def bedroom_potion(self):
        c = self.c
        self.walk_to((2, 0))
        self.face('up')
        c.press('a'); c.run(60)                                # turn on the PC
        for _ in range(4):
            c.press('a'); c.run(40)                            # withdraw item
        c.press('a'); c.run(40)                                # Potion
        c.press('a'); c.run(60)                                # x1
        c.press('a'); c.run(40)
        for _ in range(4):
            c.press('b'); c.run(40)
        if c[wNumBagItems] != 1:
            raise RuntimeError('no Potion')
        self.settle()
        self.say('potion')

    def leave_house(self):
        self.enter((1, 7), 'up')               # stairs
        if self.walk_to((7, 2)) != 'warp' and self.step('down') != 'warp':
            raise RuntimeError('front door')
        self.say('Pallet Town')

    def oak_and_starter(self):
        c = self.c
        self.walk_to((1, 10))
        self.step('up')                        # Oak stops the player
        self.mash_until(lambda: c[wCurMap] == OAKS_LAB, limit=200)
        self.until_control()
        self.say('lab')
        self.walk_to((4, 6))
        self.face('up')
        for _ in range(12):                    # first ball; yes
            c.press('a'); c.run(40)
            if c[wPartyCount] == 1:
                break
        yes_no = lambda: self.textbox() and any(c[wTileMap + row * 20 + col] == 0xed
                                                for row in range(12) for col in range(12, 20))
        for _ in range(40):                    # to the nickname question
            if yes_no():
                break
            c.run(10)
            if yes_no():
                break
            c.press('a', hold=1, release=0)
            c.run(19)
        else:
            raise TimeoutError('no nickname question')
        c.run(10)
        c.press('b'); c.run(40)                # no nickname
        self.until_control()
        self.say('starter')

    def rival(self):
        c = self.c
        for direction in ('left', 'down', 'down'):
            if not self.step(direction):
                break
        self.mash_until(lambda: c[wIsInBattle] != 0, limit=100)
        self.fight()
        self.until_control()
        self.say('rival battle over')

    def to_viridian_mart(self):
        c = self.c
        if self.walk_to((11, 5)) != 'warp' and self.step('down') != 'warp':
            raise RuntimeError('lab exit')
        self.walk_to((0, 10))
        self.step('up')                        # Route 1
        self.walk_to((0, 10))
        self.step('up')                        # Viridian City
        self.enter((19, 29), 'up')             # Mart
        self.mash_until(lambda: c[wNumBagItems] == 2, limit=100)
        for _ in range(30):                    # the clerk's text
            c.press('a'); c.run(20)
            if c[wJoyIgnore] == 0 and not self.textbox() and self.step('down'):
                break
        if c[wNumBagItems + 3] != OAKS_PARCEL:
            raise RuntimeError('no parcel')
        self.say("Oak's Parcel")

    def bag_select(self):
        c = self.c
        c.press('start'); c.run(20)
        c.press('down'); c.run(10)             # 道具
        c.press('a'); c.run(30)
        c.press('down'); c.run(10)             # item 2
        c.press('select'); c.run(40)
        c.press('b'); c.run(20)
        c.press('b'); c.run(30)
        if c[wMenuItemToSwap] != 2:
            raise RuntimeError('SELECT did not mark item 2')
        self.say('item 2 selected')

    def back_to_route_1(self):
        c = self.c
        if self.walk_to((7, 3)) != 'warp' and self.step('down') != 'warp':
            raise RuntimeError('Mart exit')
        self.walk_to((35, 20))
        self.step('down')                      # Route 1
        # A wild battle on Route 1's last row, one step from Pallet Town:
        # walking on Route 1 after the swap would corrupt wCurMap.
        checkpoint = c.checkpoint()
        for wait in range(120):
            c.restore(checkpoint)
            c.run(wait)
            result = self.walk_to((35, 10), stop_on_battle=True)
            if result == 'battle' and self.pos()[0] >= 34 and c[wMenuItemToSwap] == 2:
                self.say(f'wild battle after waiting {wait} frames')
                return
        raise RuntimeError('no wild battle on the last row of Route 1')

    def into_lab(self):
        c = self.c
        for _ in range(3):                     # the battle was on one of Route 1's last rows
            if self.pstep('down') == 'warp':
                break
        if c[wCurMap] != PALLET_TOWN:
            raise RuntimeError('Pallet Town')
        self.enter((11, 12), 'up')
        if c[WARP1_MAP] != 0xff:
            raise RuntimeError(f'right exit mat leads to {c[WARP1_MAP]:02x}, not $ff')
        self.say('lab, right exit mat leads to $ff')

    def pace_to_hall_of_fame(self):
        """Paces between (10, 5) and (9, 5), steps back onto the right exit mat
        and presses down. Leaving by the mat is itself a step, so it can take
        one more poison tick; the count is chosen by where the warp lands."""
        c = self.c
        self.step('up')                        # off the mat, to (10, 5)
        checkpoint = c.checkpoint()
        for count in range(530, 570, 2):
            c.restore(checkpoint)
            for i in range(count):
                self.pstep('up' if i % 2 == 0 else 'down')
            self.pstep('down')                 # back onto the right exit mat
            while self.textbox():
                c.press('a'); c.run(20)
            c.run(4, 'down')
            for _ in range(300):
                c.frame(0)
                if c[wCurMap] not in (OAKS_LAB, HALL_OF_FAME):
                    break
            if c[wCurMap] == HALL_OF_FAME:
                self.say(f'{count + 2} steps in the lab, the mat leads to the Hall of Fame')
                return
        raise RuntimeError('the mat never led to the Hall of Fame')

    def the_end(self):
        c = self.c
        the_end = lambda: c[wTileMap + 8 * 20 + 4] == 0x60
        for _ in range(2000):
            if the_end():
                break
            c.press('a'); c.run(28)
        else:
            raise TimeoutError('no THE END')
        c.run(600)
        self.say('THE END')


def verify(movie_path, rom_path):
    header, inputs = read_movie(movie_path)
    core = Core(rom_path, model=header['model'])
    core.load(header['state'])
    reached = False
    for keys in inputs:
        core.frame(keys)
        reached = reached or core[wCurMap] == HALL_OF_FAME
    return reached and core[wTileMap + 8 * 20 + 4] == 0x60


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    rom = Path(sys.argv[1])
    out = Path(sys.argv[2]) if len(sys.argv) > 2 else rom.with_suffix('.sbmovie')
    route = Route(rom)
    route.new_game()
    route.bedroom_potion()
    route.leave_house()
    route.oak_and_starter()
    route.rival()
    route.to_viridian_mart()
    route.bag_select()
    route.back_to_route_1()
    route.select_glitch_battle()
    route.into_lab()
    route.pace_to_hall_of_fame()
    route.the_end()
    route.c.write(out, description='Select glitch (Dokokashira door, Method #3): new game to the Hall of Fame')
    frames = len(route.c.inputs)
    print(f'Wrote {out}: {frames} frames ({frames / 59.7275 / 60:.1f} minutes)')
    print('Replaying it in a fresh core...', flush=True)
    if not verify(out, rom):
        sys.exit('Verification failed: the replay did not reach THE END')
    print('Verified: the replay reaches the Hall of Fame and THE END')


if __name__ == '__main__':
    main()

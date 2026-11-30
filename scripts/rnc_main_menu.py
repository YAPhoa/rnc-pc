#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""The runner's exit entry in Ratchet & Clank's main menu: a rewrite of ui\\export\\lobby\\main.gfx
(the front end's title and main menu, class lobby.menus::MainMenu; the same bytes in 1.00 and 1.09)
for scripts/rnc_ui_movies.py.

The main menu's list (CONTINUE, NEW GAME, CHALLENGE MODE) is built in AS3 by ShowGameTypeSelection,
as {label, available, enum} objects (enum 0 new game, 1 continue, 2 challenge mode), and handed to
SetMainMenuListData, which picks the list's frame by the count ("one_item" ... "four_items": the movie
has four item slots, the game uses three at most). ButtonA then switches on the selected enum in
MODE_GAME_TYPE (any other enum would start a new game). The difficulty and controls choices of a new
game are the same list in other modes, built elsewhere, so the entry is only on the main select
screen. The rewrite adds:

  rncExitEntry(list)   just before ShowGameTypeSelection's SetMainMenuListData: the entry, last,
                       {label: rncExitText(0), available: true, enum: EXIT_ENUM}, when the runner
                       gives a label (src/runtime_exit_game.c through src/runtime_display_page.c's
                       ExternalInterface hook; without it the call gives nothing and the menu is the
                       game's own).
  rncExitPressed()     first in ButtonA: in MODE_GAME_TYPE with the entry selected (and no attract
                       movie playing), the game's select sound and its alert, OK / Cancel
                       (alertManager.ShowAlert(rncExitText(1), rncExitText(2), rncExitAnswer,
                       AlertMenu.SEVERITY_WARN, AlertMenu.TYPE_OK_CANCEL)); true, and ButtonA
                       returns, so the game never sees the entry's enum.
  rncExitAnswer(key)   the alert's callback (the key that closed it): on OK (Keys.BUTTON_A), the
                       menu takes no more input (MODE_NONE) and rncExitGame() ends the runner as
                       closing the window does. Cancel leaves the menu as it was.

The movie also gets every button prompt set (scripts/rnc_prompt_movies.py) and keeps its exact size
(the archive is read by offset): the MainMenu methods lose their debug opcodes, and the prompt
rewrite frees what its glyphs and this code need together (rewrite_prompts' abc_edit).
"""
import hashlib

from rnc_options_page import OPS, OptionsRewrite
from rnc_prompt_movies import MOVIES, rewrite_prompts
from rnc_ui_movies import Body, Insn

MAIN = 'ui\\export\\lobby\\main.gfx'
MAIN_SHA256 = MOVIES[MAIN]
CLASS = 'lobby.menus::MainMenu'
# The entry's enum: past the game's own (0-2), as the Options pages' ids are 200 and up.
EXIT_ENUM = 200
# rncExitText's texts.
EXIT_LABEL, EXIT_TITLE, EXIT_MESSAGE = 0, 1, 2
OPS = dict(OPS, newfunction=0x40, callproperty=0x46)


class MainMenuRewrite(OptionsRewrite):
    """OptionsRewrite's helpers on lobby.menus::MainMenu."""

    def __init__(self, abc):
        self.abc = a = abc
        found = [inst for inst in a.instances if a.name_of(inst[0]) == CLASS]
        if len(found) != 1:
            raise ValueError('MainMenu not found')
        self.inst = found[0]
        self.bodies = {b.method: b for b in a.bodies}
        self.methods = {'<init>': self.inst[5]}
        for name, kind, data, _ in self.inst[6]:
            if kind & 0x0f == 1:
                self.methods[self.simple(name)] = data[1]

    def add_method(self, name, params, insns, max_stack, locals_, flags=0):
        """An instance method with a body scoped like ButtonB's."""
        a = self.abc
        like = self.body('ButtonB')
        a.methods.append([0, [0] * params, a.string(name), flags, None, None])
        index = len(a.methods) - 1
        body = Body(index, max_stack, locals_, like.init_scope, like.max_scope, b'', [], [])
        body.insns = insns
        a.bodies.append(body)
        self.inst[6].append([self.member(name), 1, [0, index], None])
        self.methods[name] = index
        self.bodies[index] = body

    def callback_uses(self, op, name):
        """The multiname of the first `op` on `name` in the new game alert's callback (the function
        ButtonA makes), which compares the alert's key with Keys.BUTTON_A."""
        made = [i.args[0] for i in self.body('ButtonA').insns if i.op == OPS['newfunction']]
        if len(made) != 1:
            raise ValueError('ButtonA: not one alert callback')
        body = self.bodies[made[0]]
        body.strip_debug()
        for insn in body.insns:
            if insn.op == OPS[op] and insn.args and self.simple(insn.args[0]) == name:
                return insn.args[0]
        raise ValueError(f'the alert callback: no {op} {name}')

    def apply(self):
        I, O, m, s = Insn, OPS, self.member, self.abc.string
        # The game's own names, as its code refers to them.
        mode = self.uses('ButtonA', 'getproperty', '_mode')
        set_mode = self.uses('ButtonA', 'initproperty', '_mode')
        game_type = self.uses('ButtonA', 'getproperty', 'MODE_GAME_TYPE')
        mode_none = self.uses('ButtonA', 'getproperty', 'MODE_NONE')
        attract = self.uses('ButtonA', 'getproperty', '_attractMoviePlaying')
        main_list = self.uses('ButtonA', 'getproperty', 'main_list')
        selected = self.uses('ButtonA', 'callproperty', 'GetSelectedData')
        enum = self.uses('ButtonA', 'getproperty', 'enum')
        external = self.uses('ButtonA', 'getlex', 'ExternalInterface')
        call = self.uses('ButtonA', 'callpropvoid', 'call')
        alerts = self.uses('ButtonA', 'getlex', 'alertManager')
        show_alert = self.uses('ButtonA', 'callpropvoid', 'ShowAlert')
        alert_menu = self.uses('ButtonA', 'getlex', 'AlertMenu')
        keys = self.callback_uses('getlex', 'Keys')
        button_a = self.callback_uses('getproperty', 'BUTTON_A')
        push = self.uses('ShowGameTypeSelection', 'callpropvoid', 'push')
        set_data = self.uses('ShowGameTypeSelection', 'callpropvoid', 'SetMainMenuListData')
        severity = self.existing(0x16, '', 'SEVERITY_WARN')
        type_ok_cancel = self.existing(0x16, '', 'TYPE_OK_CANCEL')
        text = lambda n: [I(O['getlex'], external), I(O['pushstring'], s('rncExitText')), I(O['pushbyte'], n),
                          I(O['callproperty'], call, 2), I(O['coerce_s'])]

        # rncExitEntry(list): local 2 the label.
        none = I(O['returnvoid'])
        entry = [I(O['getlocal0']), I(O['pushscope']),
                 *text(EXIT_LABEL), I(O['setlocal2']),
                 I(O['getlocal2']), I(O['iffalse'], targets=[none]),
                 I(O['getlocal1']), I(O['pushstring'], s('label')), I(O['getlocal2']),
                 I(O['pushstring'], s('available')), I(O['pushtrue']),
                 I(O['pushstring'], s('enum')), I(O['pushshort'], EXIT_ENUM),
                 I(O['newobject'], 3), I(O['callpropvoid'], push, 1),
                 none]
        self.add_method('rncExitEntry', 1, entry, 7, 3)

        # rncExitPressed(): local 1 the selected entry.
        no = I(O['pushfalse'])
        pressed = [I(O['getlocal0']), I(O['pushscope']),
                   I(O['getlocal0']), I(O['getproperty'], mode), I(O['getlocal0']), I(O['getproperty'], game_type),
                   I(O['ifne'], targets=[no]),
                   I(O['getlocal0']), I(O['getproperty'], attract), I(O['iftrue'], targets=[no]),
                   I(O['getlocal0']), I(O['getproperty'], main_list), I(O['callproperty'], selected, 0),
                   I(O['coerce_a']), I(O['setlocal1']),
                   I(O['getlocal1']), I(O['iffalse'], targets=[no]),
                   I(O['getlocal1']), I(O['getproperty'], enum), I(O['pushshort'], EXIT_ENUM),
                   I(O['ifne'], targets=[no]),
                   I(O['getlex'], external), I(O['pushstring'], s('playSound')),
                   I(O['pushstring'], s('UIMenuSelectEvent')), I(O['callpropvoid'], call, 2),
                   I(O['getlex'], alerts), *text(EXIT_TITLE), *text(EXIT_MESSAGE),
                   I(O['getlocal0']), I(O['getproperty'], m('rncExitAnswer')),
                   I(O['getlex'], alert_menu), I(O['getproperty'], severity),
                   I(O['getlex'], alert_menu), I(O['getproperty'], type_ok_cancel),
                   I(O['callpropvoid'], show_alert, 5),
                   I(O['pushtrue']), I(O['returnvalue']),
                   no, I(O['returnvalue'])]
        self.add_method('rncExitPressed', 0, pressed, 7, 2)

        # rncExitAnswer(key): the key that closed the alert.
        cancel = I(O['returnvoid'])
        answer = [I(O['getlocal0']), I(O['pushscope']),
                  I(O['getlocal1']), I(O['getlex'], keys), I(O['getproperty'], button_a),
                  I(O['ifne'], targets=[cancel]),
                  I(O['getlocal0']), I(O['getlocal0']), I(O['getproperty'], mode_none), I(O['initproperty'], set_mode),
                  I(O['getlex'], external), I(O['pushstring'], s('rncExitGame')), I(O['callpropvoid'], call, 1),
                  cancel]
        self.add_method('rncExitAnswer', 1, answer, 3, 2)

        # The entry, last in the list, right before the list goes to SetMainMenuListData (whose
        # arguments, this, the list and the callback, are on the stack then: the call leaves them).
        b = self.body('ShowGameTypeSelection')
        sets = [i for i, insn in enumerate(b.insns) if insn.op == O['callpropvoid'] and insn.args[0] == set_data]
        if len(sets) != 1 or [i.op for i in b.insns[sets[0] - 4:sets[0]]] != \
                [O['getlocal0'], O['getlocal1'], O['getlocal0'], O['getproperty']]:
            raise ValueError('ShowGameTypeSelection: not one SetMainMenuListData(list, callback)')
        self.insert(b, sets[0], [I(O['getlocal0']), I(O['getlocal1']), I(O['callpropvoid'], m('rncExitEntry'), 1)],
                    b.max_stack + 2)
        # ButtonA: the entry's press is the runner's.
        b = self.body('ButtonA')
        rest = b.insns[2]
        self.at_start('ButtonA', [I(O['getlocal0']), I(O['callproperty'], m('rncExitPressed'), 0),
                                  I(O['iffalse'], targets=[rest]), I(O['returnvoid'])], 1)
        # Room for the above: no MainMenu method keeps its debug opcodes.
        for index in set(self.methods.values()):
            if index in self.bodies:
                self.bodies[index].strip_debug()


def edit(abc):
    """The exit entry in a parsed main menu ABC (rewrite_prompts' abc_edit)."""
    MainMenuRewrite(abc).apply()


def rewrite_main_menu(data):
    """The main menu movie with the exit entry and every prompt set (same size), or ValueError when
    it is not the expected movie or the code does not fit."""
    if hashlib.sha256(data).hexdigest() != MAIN_SHA256:
        raise ValueError('not the main menu movie this rewrite was made for')
    return rewrite_prompts(data, MAIN, abc_edit=edit)[0]


if __name__ == '__main__':
    import sys
    with open(sys.argv[1], 'rb') as f:
        old = f.read()
    new = rewrite_main_menu(old)
    print(f'{len(new)} bytes, sha256 {hashlib.sha256(new).hexdigest()}')
    if len(sys.argv) > 2:
        with open(sys.argv[2], 'wb') as f:
            f.write(new)

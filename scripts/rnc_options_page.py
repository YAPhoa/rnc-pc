#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""The runner's VIDEO and GRAPHICS pages in Ratchet & Clank's Options menu, and its rows on the
game's own CONTROL and GAME OPTIONS pages: a rewrite of
ui\\export\\pause\\options.gfx (the title's and the pause menu's Options, the same bytes in 1.00 and
1.09) for scripts/rnc_ui_movies.py, served in the "display_page" group.

The game builds the menu's categories from pause.menus.Options._optionsData and shows a category
only when it has rows. Its VIDEO OPTIONS category ("video", titled with the game's own
UI_TITLE_SETTINGS_VIDEO in every language) is there but empty. The rewrite fills it from the runner
and adds a GRAPHICS OPTIONS category ("graphics", the runner's title) after it
(src/runtime_display_page.c answers these ExternalInterface calls; without it they give nothing,
the VIDEO category stays hidden and no GRAPHICS one is made, as the game ships it):

  rncSync(values, enums)  called first in SetOptionsInfo: once, the rows from rncDisplayRows /
                          rncDisplayRow ("kind\\tid\\tlabel\\tselected\\tchoice|choice...\\tcategory\\t
                          title"), as the game's own EnumOptionData and SliderOptionData, each into
                          its category (made with that title when the movie has none of that key);
                          then, every time, the brightness slider (the game's own option 8) takes the
                          value the game gives. The game sends SetOptionsInfo again after each change
                          (option_pressed), from the D-pad handler: then, before the list's SetData
                          redraws it (selection and scroll kept, as for the game's own rows):
  rncRefresh()            every runner row's label, choices and selection again from rncDisplayRow,
                          set on its EnumOptionData (found by id in its category), since one change
                          can change another row (the upscaler locks ANTI-ALIASING, DLSS names
                          UPSCALER QUALITY's native DLAA). No frame changes: nothing is constructed.
  rncOrder(categories)    in SetOptionsInfo, on the list of categories it built from the
                          Dictionary (whose order is the hash table's): the same list with GRAPHICS
                          moved right after VIDEO. (The list is centred by its placement, see
                          CATEGORIES_Y.)
  rncAdd(rows, row, key)  puts a list row into its category's rows: last, but on the game's CONTROL
                          page before its last row (RESET TO DEFAULTS). Last keeps the game's own
                          rows at their indices, which its SetOptionsInfo sets them by (GAME
                          OPTIONS: DIFFICULTY_INDEX 0, then the runner's LANGUAGE).
  rncOurs()               true on the runner's pages (VIDEO and GRAPHICS).
  rncDescribe()           at the start of UpdateOptionDescriptions (after it clears the text): the
                          selected row's description, rncDisplayInfo(id), above the rows (their
                          lists fill the place the game gives it): on the runner's pages, and for
                          the runner's rows on the game's pages (id 200 and up).
  rncLeave()              at the start of ShowCategories (leaving any page, the runner's rows are on
                          the game's pages too): rncDisplayAlert() gives "title\\tmessage" once
                          restart-only rows of the runner changed, shown as the game's OK alert.

The game's list has four kinds of rows (toggle, list, slider, command) and no header or separator
rows, so the GRAPHICS page's sections (texture; light and shadow; camera effects) are only its order.

A row's change goes out as the game's own "<screen>:option_pressed"(id, index) from the D-pad
handler; the runner takes ids 200 and up and passes the rest (brightness, 8) on to the game. Every
Options method loses its debug opcodes, which leaves room for the added code in the same size.
"""
import hashlib

from rnc_ui_movies import Abc, Body, Insn, OP, abc_tags, movie_start, pad_strings, tags

OPTIONS = 'ui\\export\\pause\\options.gfx'
OPTIONS_SHA256 = '88feb1be7f0987857adabaf68bab0cfd3d5c6000806173cc9dc9f11f4cd88f1b'
CLASS = 'pause.menus::Options'
BUILTIN = 'http://adobe.com/AS3/2006/builtin'
BRIGHTNESS_ID = 8
GRAPHICS_KEY = 'graphics'
# The game's CONTROL page: the runner's rows there go before its last row, RESET TO DEFAULTS.
CONTROLS_KEY = 'controls'
# The runner's pages reach the description's own place (_opt_desc_normal_y, under the game's
# longest list), so on them it goes up by this much (stage units, 1920x1080): between the menu
# title and the first row. GAME OPTIONS' DIFFICULTY's goes there too (under its row are the
# runner's).
DESCRIPTION_RISE = 725
# The category list is placed at this y (stage units) and grows down from it, one entry every
# CATEGORY_PITCH (the item's template height and its bottom padding, 18), so it sits centred with
# the game's own three categories (GAME, CONTROL, AUDIO). The runner adds RUNNER_CATEGORIES (VIDEO,
# GRAPHICS), so the rewrite places it half a pitch higher per added entry. It moves the placement
# itself (the movie's PlaceObject), not the list from code: a display object the code has moved is
# no longer driven by its timeline, and the timeline hides the list when a page opens.
CATEGORIES_Y = 415
CATEGORY_PITCH = 102
RUNNER_CATEGORIES = 2
CATEGORIES_NAME = b'categories_list'
OPS = dict(OP, getlocal=0x62, setlocal=0x63, getlocal3=0xd3, setlocal3=0xd7, coerce_a=0x82, coerce_s=0x85,
           convert_i=0x73, inclocal_i=0xc2, iflt=0x15, ifne=0x14, newobject=0x55, initproperty=0x68, pushshort=0x25,
           pushnull=0x20, newarray=0x56, ifeq=0x13, ifstricteq=0x19, returnvalue=0x48, ifnge=0x0f)


class OptionsRewrite:
    def __init__(self, abc):
        self.abc = a = abc
        found = [inst for inst in a.instances if a.name_of(inst[0]) == CLASS]
        if len(found) != 1:
            raise ValueError('Options not found')
        self.inst = found[0]
        self.bodies = {b.method: b for b in a.bodies}
        self.methods = {'<init>': self.inst[5]}
        for name, kind, data, _ in self.inst[6]:
            if kind & 0x0f == 1:
                self.methods[self.simple(name)] = data[1]

    def simple(self, index):
        """The name of a multiname, any kind (a Multiname's is its first operand, a QName's its second)."""
        a = self.abc
        m = a.multinames[index - 1]
        at = {0x07: 2, 0x0d: 2, 0x09: 1, 0x0e: 1, 0x0f: 1, 0x10: 1}.get(m[0])
        return a.strings[m[at] - 1].decode() if at and m[at] else '*'

    def body(self, name):
        b = self.bodies[self.methods[name]]
        b.strip_debug()
        return b

    def uses(self, method, op, name):
        """The multiname of the first `op` on `name` in `method` (the game's own reference)."""
        for insn in self.body(method).insns:
            if insn.op == OPS[op] and insn.args and self.simple(insn.args[0]) == name:
                return insn.args[0]
        raise ValueError(f'{method}: no {op} {name}')

    def late(self):
        """The runtime-named multiname SetOptionsInfo indexes its arrays with (a[i])."""
        for insn in self.body('SetOptionsInfo').insns:
            if insn.op == OP['getproperty'] and self.abc.multinames[insn.args[0] - 1][0] == 0x1b:
                return insn.args[0]
        raise ValueError('SetOptionsInfo: no a[i]')

    def existing(self, ns_kind, ns_name, name):
        """A QName the movie already has (the rewrite adds no names of other classes)."""
        before = len(self.abc.multinames)
        index = self.abc.qname(ns_kind, ns_name, name)
        if len(self.abc.multinames) != before:
            raise ValueError(f'the movie has no {ns_name}::{name}')
        return index

    def member(self, name):
        return self.abc.qname(0x16, '', name)

    def add_method(self, name, params, insns, max_stack, locals_, flags=0):
        """An instance method with a body scoped like ShowCategories'."""
        a = self.abc
        like = self.body('ShowCategories')
        a.methods.append([0, [0] * params, a.string(name), flags, None, None])
        index = len(a.methods) - 1
        body = Body(index, max_stack, locals_, like.init_scope, like.max_scope, b'', [], [])
        body.insns = insns
        a.bodies.append(body)
        self.inst[6].append([self.member(name), 1, [0, index], None])
        self.methods[name] = index
        self.bodies[index] = body

    @staticmethod
    def targeted(body):
        return {t for insn in body.insns if insn.targets for t in insn.targets} | \
            {x for e in body.exceptions for x in e[:3]}

    def insert(self, body, at, insns, stack):
        if at < len(body.insns) and body.insns[at] in self.targeted(body):
            raise ValueError('a branch to where code is inserted')
        body.insns[at:at] = insns
        body.max_stack = max(body.max_stack, stack)

    def at_start(self, name, insns, stack):
        b = self.body(name)
        if [i.op for i in b.insns[:2]] != [OP['getlocal0'], OP['pushscope']]:
            raise ValueError(f'{name}: unexpected method start')
        self.insert(b, 2, insns, stack)

    def apply(self):
        a, I, O, m = self.abc, Insn, OPS, self.member
        # The game's own names, as its code refers to them.
        options_data = self.uses('SetOptionsInfo', 'getproperty', '_optionsData')
        video_key = self.uses('<init>', 'getproperty', 'VIDEO_KEY')
        options = self.uses('SetOptionsInfo', 'getproperty', 'options')
        length = self.uses('SetOptionsInfo', 'getproperty', 'length')
        enum = self.uses('SetOptionsInfo', 'getproperty', 'enum')
        value = self.uses('SetOptionsInfo', 'setproperty', 'value')
        options_list = self.uses('SetOptionsInfo', 'getproperty', 'options_list')
        selected_data = self.uses('SetOptionsInfo', 'callproperty', 'GetSelectedData')
        external = self.uses('DPad', 'getlex', 'ExternalInterface')
        call = self.uses('DPad', 'callpropvoid', 'call')
        slider = self.uses('<init>', 'constructprop', 'SliderOptionData')
        enum_data = self.uses('<init>', 'constructprop', 'EnumOptionData')
        current = self.uses('ShowItems', 'initproperty', '_currentCategory')
        category_key = self.uses('ShowItems', 'getproperty', 'categoryKey')
        categories_list = self.uses('SetOptionsInfo', 'getproperty', 'categories_list')
        description = self.uses('UpdateOptionDescriptions', 'getproperty', 'option_description')
        txt = self.uses('UpdateOptionDescriptions', 'getproperty', 'txt')
        html = self.uses('UpdateOptionDescriptions', 'setproperty', 'htmlText')
        y = self.uses('UpdateOptionDescriptions', 'setproperty', 'y')
        normal_y = self.uses('UpdateOptionDescriptions', 'getproperty', '_opt_desc_normal_y')
        alerts = self.uses('ButtonA', 'getlex', 'alertManager')
        show_alert = self.uses('ButtonA', 'callpropvoid', 'ShowAlert')
        alert_menu = self.uses('ButtonA', 'getlex', 'AlertMenu')
        late = self.late()
        push = self.existing(0x08, BUILTIN, 'push')
        split = self.existing(0x08, BUILTIN, 'split')
        splice = self.existing(0x08, BUILTIN, 'splice')
        index_of = self.existing(0x08, BUILTIN, 'indexOf')
        severity = self.existing(0x16, '', 'SEVERITY_INFO')
        type_ok = self.existing(0x16, '', 'TYPE_OK')
        s = a.string
        field = lambda local, i: [I(O['getlocal'], local), I(O['pushbyte'], i), I(O['getproperty'], late)]

        # rncSync(values, enums): locals 3 the VIDEO rows, 4 the count, 5 the row, 6 its fields, 7 its
        # category's rows.
        bright, loop, next_, cond, row_enum = I(O['getlocal2']), I(O['label']), I(O['inclocal_i'], 5), \
            I(O['getlocal'], 5), I(O['getlocal0'])
        refresh = I(O['getlocal0'])
        have = I(O['getlocal'], 7)
        category = lambda: [I(O['getlocal0']), I(O['getproperty'], options_data), *field(6, 5)]
        end, bloop, bnext, bcond = I(O['returnvoid']), I(O['label']), I(O['inclocal_i'], 4), I(O['getlocal'], 4)
        sync = [I(O['getlocal0']), I(O['pushscope']),
                I(O['getlocal0']), I(O['getproperty'], options_data), I(O['getlocal0']), I(O['getproperty'], video_key),
                I(O['getproperty'], late), I(O['getproperty'], options), I(O['coerce_a']), I(O['setlocal3']),
                I(O['getlocal3']), I(O['getproperty'], length), I(O['pushbyte'], 0), I(O['ifne'], targets=[refresh]),
                I(O['getlex'], external), I(O['pushstring'], s('rncDisplayRows')), I(O['callproperty'], call, 1),
                I(O['convert_i']), I(O['setlocal'], 4),
                I(O['pushbyte'], 0), I(O['setlocal'], 5), I(O['jump'], targets=[cond]),
                loop,
                I(O['getlex'], external), I(O['pushstring'], s('rncDisplayRow')), I(O['getlocal'], 5),
                I(O['callproperty'], call, 2), I(O['coerce_s']), I(O['pushstring'], s('\t')),
                I(O['callproperty'], split, 1), I(O['coerce_a']), I(O['setlocal'], 6),
                # its category, made {label: title, options: []} when the movie has none of that key
                *category(), I(O['getproperty'], late), I(O['coerce_a']), I(O['setlocal'], 7),
                I(O['getlocal'], 7), I(O['iftrue'], targets=[have]),
                *category(), I(O['pushstring'], s('label')), *field(6, 6), I(O['pushstring'], s('options')),
                I(O['newarray'], 0), I(O['newobject'], 2), I(O['setproperty'], late),
                *category(), I(O['getproperty'], late), I(O['coerce_a']), I(O['setlocal'], 7),
                have, I(O['getproperty'], options), I(O['coerce_a']), I(O['setlocal'], 7),
                *field(6, 0), I(O['pushstring'], s('s')), I(O['ifne'], targets=[row_enum]),
                # a slider: the game's brightness
                I(O['getlocal'], 7), I(O['findpropstrict'], slider),
                I(O['pushstring'], s('label')), *field(6, 2),
                I(O['pushstring'], s('enum')), *field(6, 1), I(O['convert_i']),
                I(O['pushstring'], s('value')), *field(6, 3), I(O['convert_d']),
                I(O['newobject'], 3), I(O['constructprop'], slider, 1), I(O['callpropvoid'], push, 1),
                I(O['jump'], targets=[next_]),
                # a list of choices, through rncAdd
                row_enum, I(O['getlocal'], 7), I(O['findpropstrict'], enum_data),
                I(O['pushstring'], s('label')), *field(6, 2),
                I(O['pushstring'], s('enum')), *field(6, 1), I(O['convert_i']),
                I(O['pushstring'], s('values')), *field(6, 4), I(O['pushstring'], s('|')),
                I(O['callproperty'], split, 1),
                I(O['pushstring'], s('selectedIndex')), *field(6, 3), I(O['convert_i']),
                I(O['pushstring'], s('looping')), I(O['pushfalse']),
                I(O['newobject'], 5), I(O['constructprop'], enum_data, 1), *field(6, 5),
                I(O['callpropvoid'], m('rncAdd'), 3),
                next_,
                cond, I(O['getlocal'], 4), I(O['iflt'], targets=[loop]), I(O['jump'], targets=[bright]),
                # built before: every row's label, choices and selection again (one change can change
                # another row's, e.g. the upscaler locks ANTI-ALIASING)
                refresh, I(O['callpropvoid'], m('rncRefresh'), 0),
                # the brightness the game gives (enums/values are its option lists)
                bright, I(O['iffalse'], targets=[end]),
                I(O['getlocal2']), I(O['pushbyte'], BRIGHTNESS_ID), I(O['callproperty'], index_of, 1),
                I(O['convert_i']), I(O['setlocal'], 5),
                I(O['getlocal'], 5), I(O['pushbyte'], 0), I(O['iflt'], targets=[end]),
                I(O['pushbyte'], 0), I(O['setlocal'], 4), I(O['jump'], targets=[bcond]),
                bloop,
                I(O['getlocal3']), I(O['getlocal'], 4), I(O['getproperty'], late), I(O['getproperty'], enum),
                I(O['pushbyte'], BRIGHTNESS_ID), I(O['ifne'], targets=[bnext]),
                I(O['getlocal3']), I(O['getlocal'], 4), I(O['getproperty'], late),
                I(O['getlocal1']), I(O['getlocal'], 5), I(O['getproperty'], late), I(O['convert_d']),
                I(O['setproperty'], value),
                bnext,
                bcond, I(O['getlocal3']), I(O['getproperty'], length), I(O['iflt'], targets=[bloop]),
                end]
        self.add_method('rncSync', 2, sync, 14, 8)

        # rncAdd(rows, row, key)
        plain = I(O['getlocal1'])
        add = [I(O['getlocal0']), I(O['pushscope']),
               I(O['getlocal3']), I(O['pushstring'], s(CONTROLS_KEY)), I(O['ifne'], targets=[plain]),
               I(O['getlocal1']), I(O['getlocal1']), I(O['getproperty'], length), I(O['pushbyte'], 1),
               I(O['subtract']), I(O['pushbyte'], 0), I(O['getlocal2']), I(O['callpropvoid'], splice, 3),
               I(O['returnvoid']),
               plain, I(O['getlocal2']), I(O['callpropvoid'], push, 1), I(O['returnvoid'])]
        self.add_method('rncAdd', 3, add, 5, 4)

        # rncRefresh(): locals 1 the count, 2 the row, 3 its fields, 4 its category's rows, 5 the index
        # there, 6 the row's EnumOptionData (found by its id; the slider is the game's, left alone).
        label, values, selected = (self.existing(0x16, '', n) for n in ('label', 'values', 'selectedIndex'))
        r_loop, r_next, r_cond = I(O['label']), I(O['inclocal_i'], 2), I(O['getlocal2'])
        j_loop, j_next, j_cond = I(O['label']), I(O['inclocal_i'], 5), I(O['getlocal'], 5)
        refresh_rows = [
            I(O['getlocal0']), I(O['pushscope']),
            I(O['getlex'], external), I(O['pushstring'], s('rncDisplayRows')), I(O['callproperty'], call, 1),
            I(O['convert_i']), I(O['setlocal1']),
            I(O['pushbyte'], 0), I(O['setlocal2']), I(O['jump'], targets=[r_cond]),
            r_loop,
            I(O['getlex'], external), I(O['pushstring'], s('rncDisplayRow')), I(O['getlocal2']),
            I(O['callproperty'], call, 2), I(O['coerce_s']), I(O['pushstring'], s('\t')),
            I(O['callproperty'], split, 1), I(O['coerce_a']), I(O['setlocal3']),
            *field(3, 0), I(O['pushstring'], s('s')), I(O['ifeq'], targets=[r_next]),
            I(O['getlocal0']), I(O['getproperty'], options_data), *field(3, 5), I(O['getproperty'], late),
            I(O['coerce_a']), I(O['setlocal'], 4),
            I(O['getlocal'], 4), I(O['iffalse'], targets=[r_next]),
            I(O['getlocal'], 4), I(O['getproperty'], options), I(O['coerce_a']), I(O['setlocal'], 4),
            I(O['pushbyte'], 0), I(O['setlocal'], 5), I(O['jump'], targets=[j_cond]),
            j_loop,
            I(O['getlocal'], 4), I(O['getlocal'], 5), I(O['getproperty'], late), I(O['coerce_a']),
            I(O['setlocal'], 6),
            I(O['getlocal'], 6), I(O['getproperty'], enum), *field(3, 1), I(O['convert_i']),
            I(O['ifne'], targets=[j_next]),
            I(O['getlocal'], 6), *field(3, 2), I(O['setproperty'], label),
            I(O['getlocal'], 6), *field(3, 4), I(O['pushstring'], s('|')), I(O['callproperty'], split, 1),
            I(O['setproperty'], values),
            I(O['getlocal'], 6), *field(3, 3), I(O['convert_i']), I(O['setproperty'], selected),
            I(O['jump'], targets=[r_next]),
            j_next,
            j_cond, I(O['getlocal'], 4), I(O['getproperty'], length), I(O['iflt'], targets=[j_loop]),
            r_next,
            r_cond, I(O['getlocal1']), I(O['iflt'], targets=[r_loop]),
            I(O['returnvoid'])]
        self.add_method('rncRefresh', 0, refresh_rows, 5, 7)

        # rncOrder(categories): locals 1 the list, 2 the new one, 3 GRAPHICS' entry, 4 the index,
        # 5 the entry, 6 GRAPHICS placed.
        l1, n1, c1 = I(O['label']), I(O['inclocal_i'], 4), I(O['getlocal'], 4)
        l2, n2, c2 = I(O['label']), I(O['inclocal_i'], 4), I(O['getlocal'], 4)
        go, done_order = I(O['pushbyte'], 0), I(O['getlocal2'])
        entry = [I(O['getlocal1']), I(O['getlocal'], 4), I(O['getproperty'], late)]
        order = [I(O['getlocal0']), I(O['pushscope']),
                 I(O['pushnull']), I(O['setlocal3']), I(O['newarray'], 0), I(O['setlocal2']),
                 I(O['pushfalse']), I(O['setlocal'], 6),
                 I(O['pushbyte'], 0), I(O['setlocal'], 4), I(O['jump'], targets=[c1]),
                 l1, *entry, I(O['getproperty'], category_key), I(O['pushstring'], s(GRAPHICS_KEY)),
                 I(O['ifne'], targets=[n1]),
                 *entry, I(O['setlocal3']),
                 n1, c1, I(O['getlocal1']), I(O['getproperty'], length), I(O['iflt'], targets=[l1]),
                 I(O['getlocal3']), I(O['iftrue'], targets=[go]), I(O['getlocal1']), I(O['returnvalue']),
                 go, I(O['setlocal'], 4), I(O['jump'], targets=[c2]),
                 l2, *entry, I(O['setlocal'], 5),
                 I(O['getlocal'], 5), I(O['getlocal3']), I(O['ifstricteq'], targets=[n2]),
                 I(O['getlocal2']), I(O['getlocal'], 5), I(O['callpropvoid'], push, 1),
                 I(O['getlocal'], 5), I(O['getproperty'], category_key), I(O['getlocal0']),
                 I(O['getproperty'], video_key), I(O['ifne'], targets=[n2]),
                 I(O['getlocal2']), I(O['getlocal3']), I(O['callpropvoid'], push, 1),
                 I(O['pushtrue']), I(O['setlocal'], 6),
                 n2, c2, I(O['getlocal1']), I(O['getproperty'], length), I(O['iflt'], targets=[l2]),
                 I(O['getlocal'], 6), I(O['iftrue'], targets=[done_order]),
                 I(O['getlocal2']), I(O['getlocal3']), I(O['callpropvoid'], push, 1),
                 done_order, I(O['returnvalue'])]
        self.add_method('rncOrder', 1, order, 5, 7)

        # rncOurs(): true on the runner's pages.
        yes = I(O['pushtrue'])
        ours = [I(O['getlocal0']), I(O['pushscope']),
                I(O['getlocal0']), I(O['getproperty'], current), I(O['getlocal0']), I(O['getproperty'], video_key),
                I(O['ifeq'], targets=[yes]),
                I(O['getlocal0']), I(O['getproperty'], current), I(O['pushstring'], s(GRAPHICS_KEY)),
                I(O['ifeq'], targets=[yes]),
                I(O['pushfalse']), I(O['returnvalue']),
                yes, I(O['returnvalue'])]
        self.add_method('rncOurs', 0, ours, 3, 1)

        # rncDescribe(): local 1 the selected row. On the game's pages only the runner's rows (id 200
        # and up; a row without an id is not one): their rows reach the game's place as well.
        done, show = I(O['returnvoid']), I(O['getlocal0'])
        describe = [I(O['getlocal0']), I(O['pushscope']),
                    I(O['getlocal0']), I(O['getproperty'], options_list), I(O['callproperty'], selected_data, 0),
                    I(O['coerce_a']), I(O['setlocal1']),
                    I(O['getlocal1']), I(O['iffalse'], targets=[done]),
                    I(O['getlocal0']), I(O['callproperty'], m('rncOurs'), 0), I(O['iftrue'], targets=[show]),
                    I(O['getlocal1']), I(O['getproperty'], enum), I(O['pushshort'], 200),
                    I(O['ifnge'], targets=[done]),
                    show, I(O['getproperty'], description), I(O['getlocal0']),
                    I(O['getproperty'], normal_y), I(O['pushshort'], DESCRIPTION_RISE), I(O['subtract']),
                    I(O['setproperty'], y),
                    I(O['getlocal0']), I(O['getproperty'], description), I(O['getproperty'], txt),
                    I(O['getlex'], external), I(O['pushstring'], s('rncDisplayInfo')), I(O['getlocal1']),
                    I(O['getproperty'], enum), I(O['callproperty'], call, 2), I(O['setproperty'], html),
                    done]
        self.add_method('rncDescribe', 0, describe, 4, 2)

        # rncLeave(): local 1 the answer, 2 its fields. On every page: the runner answers "" unless
        # one of its own restart-only rows changed (GAME OPTIONS' LANGUAGE is on a game page).
        out = I(O['returnvoid'])
        leave = [I(O['getlocal0']), I(O['pushscope']),
                 I(O['getlex'], external), I(O['pushstring'], s('rncDisplayAlert')), I(O['callproperty'], call, 1),
                 I(O['coerce_s']), I(O['setlocal1']),
                 I(O['getlocal1']), I(O['iffalse'], targets=[out]),
                 I(O['getlocal1']), I(O['pushstring'], s('\t')), I(O['callproperty'], split, 1), I(O['coerce_a']),
                 I(O['setlocal2']),
                 I(O['getlex'], alerts), *field(2, 0), *field(2, 1),
                 I(O['getlocal0']), I(O['getproperty'], m('rncAlertDone')),
                 I(O['getlex'], alert_menu), I(O['getproperty'], severity),
                 I(O['getlex'], alert_menu), I(O['getproperty'], type_ok),
                 I(O['callpropvoid'], show_alert, 5),
                 out]
        self.add_method('rncLeave', 0, leave, 6, 3)
        # The alert's callback: any arguments (rest), nothing to do.
        self.add_method('rncAlertDone', 0, [I(O['getlocal0']), I(O['pushscope']), I(O['returnvoid'])], 1, 2,
                        flags=0x04)

        self.at_start('SetOptionsInfo', [I(O['getlocal0']), I(O['getlocal2']), I(O['getlocal'], 4),
                                         I(O['callpropvoid'], m('rncSync'), 2)], 3)
        b = self.body('UpdateOptionDescriptions')
        sets = [i for i, insn in enumerate(b.insns) if insn.op == O['setproperty'] and insn.args[0] == html]
        if not sets:
            raise ValueError('UpdateOptionDescriptions: no htmlText')
        self.insert(b, sets[0] + 1, [I(O['getlocal0']), I(O['callpropvoid'], m('rncDescribe'), 0)], 1)
        # DIFFICULTY's description: the game puts it at categories_list.y + 86, under the page's one
        # row; the runner's rows (TEXT and VOICE LANGUAGE) fill that place, so it goes above the rows
        # with theirs: _opt_desc_normal_y - DESCRIPTION_RISE.
        under = [i for i in range(len(b.insns) - 5)
                 if [x.op for x in b.insns[i:i + 5]] == [O['getlocal0'], O['getproperty'], O['getproperty'],
                                                          O['pushbyte'], O['add']]
                 and b.insns[i + 1].args[0] == categories_list and b.insns[i + 4 + 1].op == O['setproperty']
                 and b.insns[i + 5].args[0] == y]
        if len(under) != 1:
            raise ValueError(f'UpdateOptionDescriptions: {len(under)} categories_list.y + n descriptions, not one')
        if any(x in self.targeted(b) for x in b.insns[under[0]:under[0] + 5]):
            raise ValueError('UpdateOptionDescriptions: a branch into the difficulty description\'s place')
        b.insns[under[0]:under[0] + 5] = [I(O['getlocal0']), I(O['getproperty'], normal_y),
                                          I(O['pushshort'], DESCRIPTION_RISE), I(O['subtract'])]
        self.at_start('ShowCategories', [I(O['getlocal0']), I(O['callpropvoid'], m('rncLeave'), 0)], 1)
        # The categories in the menu's order: before SetOptionsInfo hands its list (local 7) over.
        b = self.body('SetOptionsInfo')
        hands = [i for i, insn in enumerate(b.insns[:-2]) if insn.op == O['getlocal0']
                 and b.insns[i + 1].op == O['getproperty'] and b.insns[i + 1].args[0] == categories_list
                 and b.insns[i + 2].op == O['getlocal'] and b.insns[i + 2].args[0] == 7]
        if len(hands) != 1:
            raise ValueError('SetOptionsInfo: not one categories_list.SetData(list)')
        self.insert(b, hands[0], [I(O['getlocal0']), I(O['getlocal'], 7), I(O['callproperty'], m('rncOrder'), 1),
                                  I(O['coerce_a']), I(O['setlocal'], 7)], 2)
        # Room for the above: no Options method keeps its debug opcodes.
        for index in set(self.methods.values()):
            if index in self.bodies:
                self.bodies[index].strip_debug()


def rewrite_options(data):
    """The rewritten Options movie (same size), or ValueError when it is not the expected one."""
    if hashlib.sha256(data).hexdigest() != OPTIONS_SHA256:
        raise ValueError('not the Options movie this rewrite was made for')
    found = abc_tags(data)
    if len(found) != 1:
        raise ValueError('expected one DoABC tag')
    body, length, at = found[0]
    end = body + length
    abc = Abc(data[at:end])
    OptionsRewrite(abc).apply()
    new = abc.encode()
    if len(new) > end - at:
        # The other classes' debug opcodes too.
        for b in abc.bodies:
            b.strip_debug()
        new = abc.encode()
    if len(new) > end - at:
        raise ValueError(f'the rewritten ABC is {len(new) - (end - at)} bytes too long')
    pad_strings(abc, end - at - len(new))
    new = abc.encode()
    assert len(new) == end - at
    return place_categories(data[:at] + new + data[end:])


def place_categories(data):
    """The movie with the category list's PlaceObject2 raised by half a pitch per runner category: the
    matrix keeps its bit widths (translation only), so the size does not change."""
    found = []

    def walk(pos):
        for code, _, body, length in tags(data, pos):
            if code == 39:  # DefineSprite: id, frame count, its tags
                walk(body + 4)
            elif code == 26 and data[body] == 0x26 and data.find(b'\0', body) > body:
                # flags: character, matrix, name; then depth, character, matrix, name
                if data[body + length - len(CATEGORIES_NAME) - 1:body + length] == CATEGORIES_NAME + b'\0':
                    found.append(body + 5)
    walk(movie_start(data))
    if len(found) != 1:
        raise ValueError(f'{len(found)} categories_list placements, not one')
    m = found[0]
    bits = int.from_bytes(data[m:m + 8], 'big')

    def field(pos, width):
        return (bits >> (64 - pos - width)) & ((1 << width) - 1)
    if field(0, 1) or field(1, 1):
        raise ValueError('categories_list: the matrix has scale or rotation')
    n = field(2, 5)
    ty = field(7 + n, n)
    ty -= (1 << n) if ty >> (n - 1) else 0
    if ty != CATEGORIES_Y * 20:
        raise ValueError(f'categories_list: placed at y {ty / 20}, not {CATEGORIES_Y}')
    ty = (CATEGORIES_Y - RUNNER_CATEGORIES * CATEGORY_PITCH // 2) * 20
    if not -(1 << (n - 1)) <= ty < 1 << (n - 1):
        raise ValueError('categories_list: the new y does not fit the matrix')
    shift = 64 - (7 + n) - n
    bits = (bits & ~(((1 << n) - 1) << shift)) | ((ty & ((1 << n) - 1)) << shift)
    return data[:m] + bits.to_bytes(8, 'big') + data[m + 8:]


if __name__ == '__main__':
    import sys
    with open(sys.argv[1], 'rb') as f:
        old = f.read()
    new = rewrite_options(old)
    print(f'{len(new)} bytes, sha256 {hashlib.sha256(new).hexdigest()}')
    if len(sys.argv) > 2:
        with open(sys.argv[2], 'wb') as f:
            f.write(new)

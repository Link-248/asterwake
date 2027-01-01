"""Preparation copy, measured in Slab design units. No Android SDK or installed desktop fonts needed."""
import math
import os
import re
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
import launcher_src

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / 'app/tests'))
sys.path[:0] = [str(Path(__file__).resolve().parents[2] / 'tools')]
import i18n_xml as X  # noqa: E402

APP = launcher_src.APP
MAIN = APP / 'main/java/dev/nxnative/android'
DEVICE = APP / 'ondevice/java/dev/nxnative/android'
SCREENS = [(411, 891), (891, 411), (731, 411), (360, 640)]
SLAB, HOME, SHELF, COVER, WORK, PAGE, BOOT, UI = [
    (MAIN / (name + '.java')).read_text() for name in
    ('Slab', 'GroupsHome', 'Shelf', 'Cover', 'GroupsWork', 'GroupsPage', 'PrepareOverlay', 'Ui')]
JOB, PANEL, SERVICE = [(DEVICE / (name + '.java')).read_text() for name in ('Job', 'Ondevice', 'PackService')]
DIALOG = (MAIN / 'GroupsDialog.java').read_text()
SKIN = (MAIN / 'PanelSkin.java').read_text()
RES = {p.parent.name: X.parse(p)['strings'] for p in sorted(X.RES.glob('values*/strings.xml'))}

# Per-codepoint advances without kerning, with a little extra for rounding. System fallback varies by
# phone. Budget 1.05 em for ideographs, kana and Hangul, .8 for Arabic (1.1 for wide letters),
# .72 for Cyrillic and .6 for other missing lowercase letters. Combining marks add no advance.
MEASURE = r"""
import java.awt.Font;
import java.awt.font.FontRenderContext;
import java.io.File;
import java.nio.charset.StandardCharsets;

class Measure {
    static double estimate(int c) {
        if (Character.getType(c) == Character.NON_SPACING_MARK || Character.getType(c) == Character.FORMAT) return 0;
        if (Character.isSpaceChar(c)) return .32;
        if (c >= 0x2e80) return 1.05;
        if (Character.UnicodeScript.of(c) == Character.UnicodeScript.ARABIC)
            return "سشصضطظ".indexOf(c) >= 0 ? 1.1 : .8;
        if ("MWЖШЩЮФжшщюф".indexOf(c) >= 0) return 1;
        if (Character.isUpperCase(c)) return .78;
        if (Character.UnicodeScript.of(c) == Character.UnicodeScript.CYRILLIC) return .72;
        if ("iltf.,:’'()".indexOf(c) >= 0) return .35;
        return "mw%".indexOf(c) >= 0 ? .92 : .60;
    }

    public static void main(String[] args) throws Exception {
        FontRenderContext ctx = new FontRenderContext(null, true, true);
        int[] chars = new String(System.in.readAllBytes(), StandardCharsets.UTF_8).codePoints().toArray();
        for (String name : args) {
            File file = new File(name);
            Font f = file.exists() ? Font.createFont(Font.TRUETYPE_FONT, file).deriveFont(1000f) : null;
            if (f == null) System.err.println("Estimating all advances: missing " + file.getName());
            System.out.print(f == null ? 1.25 : f.getLineMetrics("Ag", ctx).getHeight() / 1000);
            for (int c : chars) {
                double w = f != null && f.canDisplay(c) ?
                    f.getStringBounds(Character.toString(c), ctx).getWidth() / 1000 : estimate(c);
                System.out.print(" " + w);
            }
            System.out.println();
        }
    }
}
"""


def match(src, pattern):
    m = re.search(pattern, src)
    if not m:
        raise AssertionError('Layout changed, check the measurement for ' + pattern)
    return m.groups()


def num(src, pattern):
    return float(match(src, pattern)[0])


def constant(src, name):
    return num(src, rf'\b{name} = ([.\d]+)f?[,;]')


def words(src, field, wide):
    a, b, font, lines = match(src, rf'\b{field} = (?:lines\()?s.words\(.*?, (?:s.wide \? (\d+) : )?(\d+), Slab.(\w+), (\d+)\)')
    return int(a if a and wide else b), font, int(lines)


def rows(text, widths, em):
    """Greedy wrapping at spaces and East Asian letters. Break long words only when wider than a line."""
    count = 0
    for line in text.split('\n'):
        count += 1
        used = 0
        for part in re.findall(r'[\u2e80-\uffff]|[^\s\u2e80-\uffff]+|\s+', line):
            w = sum(widths[c] for c in part)
            if part.isspace() or used + w <= em:
                used += w
                continue
            if used:
                count += 1
            used = 0
            for c in part:
                if used + widths[c] > em:
                    count += 1
                    used = 0
                used += widths[c]
    return count


def keys(src):
    return set(re.findall(r'(?:R.string\.|Words.s\(")(\w+)', src))


def between(src, first, last):
    return src.split(first, 1)[1].split(last, 1)[0]


class PrepareTexts(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        names = re.findall(r'R.font.(\w+)', SLAB)
        paths = [X.RES / 'font' / (n + '.ttf') for n in names]
        cls.old = 'Getting ready, 67% · Translating shaders · 630 of 1,000 (step 4 of 5)'
        chars = sorted(set(cls.old + '0123456789 · +%?٪١٠٠٫' + ''.join(t for d in RES.values() for t in d.values())))
        jdk = Path(os.environ['JAVA_HOME']) / 'bin' if 'JAVA_HOME' in os.environ else None
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / 'Measure.java'
            src.write_text(MEASURE)
            subprocess.run([jdk / 'javac' if jdk else 'javac', '--release', '17', src], check=True)
            data = subprocess.run([jdk / 'java' if jdk else 'java', '-Djava.awt.headless=true', '-Djava.io.tmpdir=' + tmp,
                                   '-cp', tmp, 'Measure', *paths], input=''.join(chars), text=True, stdout=subprocess.PIPE, check=True)
        cls.fonts = {}
        if len(data.stdout.splitlines()) != 3:
            raise AssertionError('Expected all three Slab typefaces')
        for weight, line in zip(('BOLD', 'SEMI', 'HEAVY'), data.stdout.splitlines()):
            height, *widths = map(float, line.split())
            if len(chars) != len(widths):
                raise AssertionError('Missing advances')
            cls.fonts[weight] = height, dict(zip(chars, widths))

    def test_fit(self):
        errors = {}
        for w, h in SCREENS:
            for scale in (1, 2):
                self.layout(w, h, scale, errors)
        self.assertFalse(bool(errors), '\n' + '\n'.join(errors.values()))

    def layout(self, w, h, scale, errors):
        wide = w >= num(SLAB, r'screenWidthDp >= (\d+)') and w > h
        unit = min(w / constant(SLAB, 'WIDE_W'), h / constant(SLAB, 'WIDE_H')) if wide else w / constant(SLAB, 'PHONE_W')
        unit = min(constant(SLAB, 'LARGEST'), max(constant(SLAB, 'SMALLEST'), unit))
        text = min(scale, constant(SLAB, 'MAX_TEXT_SCALE'))
        across = w / unit
        hero = constant(HOME, 'HERO')
        shelf = across - hero - num(HOME, r'wide - HERO - (\d+)') if wide else across
        room = shelf - 2 * constant(HOME, 'SHELF_SIDE') + (num(HOME, r'SHELF_SIDE \+ \(s.wide \? (\d+)') if wide else 0)
        gap = constant(HOME, 'GAP') + (0 if wide else num(HOME, r'wide \? GAP : GAP \+ (\d+)'))
        per = max(int(num(HOME, r's.wide \|\| more \? (\d+)')), int((room + gap) / (constant(HOME, 'TILE' if wide else 'PHONE_TILE') + gap)))
        tile = (room - (per - 1) * gap) / per
        span = num(HOME, r'shelf.add\(card, .*?s.wide \? (\d+) \* tile \+ gap')
        card = span * tile + gap if wide else room
        self.assertIn('(s.wide ? tile : CARD) * s.text', HOME)
        height = (tile if wide else constant(HOME, 'CARD')) * text
        left, right, bottom = map(int, match(SHELF, r'foot.setMargins\(s.px\((\d+)\), 0, s.px\((\d+)\), s.px\((\d+)\)'))
        top = num(SHELF, r'top.setMargins\(s.px\(\d+\), s.px\((\d+)')
        head, name, says = [words(SHELF, k, wide) for k in ('head', 'name', 'says')]
        self.assertEqual(says[2], 2)
        self.assertLessEqual(sum(size * self.fonts[font][0] * text * lines for size, font, lines in (head, name, says)) + top + bottom, height)
        if (w, h) == (731, 411):
            self.assertGreater(rows(self.old, self.fonts['BOLD'][1], (card-left-right) / (says[0]*text)), 1)
        row = room - (num(HOME, r'rows\(g, room - \(s.wide \? (\d+)') if wide else 0)
        side = constant(COVER, 'LINE') + num(COVER, r's.px\(LINE \+ (\d+)\), 0, s.px\(room\)')
        row -= constant(HOME, 'ROOM') + side
        title = num(COVER, r's.style\(this, line \? (\d+)')
        state = title * num(COVER, r'STATE = ([.\d]+)f')
        lines = int(num(COVER, r'STATE_LINES = (\d+)'))
        self.assertLessEqual((title + state * lines) * self.fonts['BOLD'][0], constant(HOME, 'ROW_STEP') - num(HOME, r'ROW_STEP - (\d+)'))
        a, b = map(int, match(HOME, r's.px\(HERO - (\d+) - (\d+)'))
        dock = constant(HOME, 'DOCK') * (1 + num(HOME, r'DOCK \* \(1 \+ ([.\d]+)f') * (text - 1))
        chosen = hero - a - b if wide else across - 2*num(HOME, r'il.setMargins\(s.px\((\d+)') - dock + num(HOME, r'll.setMarginEnd\(s.px\(dock\(\) \+ over - (\d+)')
        work = across - (constant(WORK, 'INFO') if wide else num(WORK, r'left \+ INFO : (\d+)')) - num(WORK, r'wide = across - x - (\d+)')
        page = num(PAGE, r'info\(20, 2\);[\s\S]*?new LayoutParams\(s.px\((\d+)') if wide else across - 2*num(PAGE, r'tall - 50[\s\S]*?lp.setMargins\(s.px\((\d+)')
        steps = keys(between(JOB, 'static String stepText(int', 'return t[i]')) | keys(between(JOB, 'int i = current();\n        if (PackLock.WAITING', 'return stepText(i);')) | {'groups_waiting'}
        reasons = keys(between(JOB, 'String reasonText(', 'String buildKey('))
        compact = reasons - {'job_by_you', 'job_limit', 'job_refused', 'job_tools', 'job_battery', 'job_storage_help'} | {'job_resume', 'job_low', 'job_storage'}
        other = set('groups_turn groups_ready_to_play state_soon job_not_started prepare_could_not_prepare home_shaders_need_one_update'.split())
        statuses = set('common_not_in_this_app_version groups_ready_to_play groups_needs_access home_needs_preparing home_preparing_not_finished home_preparing prepare_save_folder_gone home_game_file_gone state_other_version state_other_data state_unreadable home_unsupported_game_version game_shaders_needed home_ready_lacks home_ready_updating_shaders prepare_ready_u00b7_checking_shaders_u2026 prepare_ready_u00b7_older_shaders'.split())
        side, phone_side = map(int, match(DIALOG, r's.wide \? SIDE \+ (\d+) : (\d+)'))
        panel = constant(DIALOG, 'WIDE_BOX') - 2*(constant(DIALOG, 'SIDE') + side) if wide else across - 2*phone_side
        panel -= 2*num(UI, r'LinearLayout card\(Context c\)[\s\S]*?int p = dp\(c, (\d+)') / unit
        body = num(UI, r'TextView body\(.*?return text\(c, s, (\d+)')
        small = num(UI, r'TextView small\(.*?return text\(c, s, (\d+)')
        boot = between(BOOT, 'private void prepareShow()', 'prepareView = scrim;')
        note = num(boot, r'note.setMaxWidth\(Math.round\((\d+)')
        boot_sizes = {field: int(size) for field, size in re.findall(r'(\w+) = prepareText\(.*?, [\w.]+, (\d+)\);', boot)}
        actions = ['prepare_retry', 'prepare_resume', 'prepare_pause', 'prepare_start', 'settings_update']
        detail = keys(between(JOB, 'String shadersStepText()', 'String buildKey()')) | keys((DEVICE/'PrepareProgress.java').read_text())
        detail |= keys((MAIN/'PrepareText.java').read_text().split('static String needsPreparing')[0])
        detail |= keys(between(PANEL, 'boolean failed = "failed".equals(st), outdated', 'autoSheet(needsTap'))
        detail |= set('compute_empty compute_checkpoint compute_tile compute_skipped compute_not_needed compute_left_out compute_made_later prepare_gpu_failed prepare_imported_changed prepare_imported_incomplete_shader_scan prepare_generated_split_missing prepare_ready_to_play_it_builds err_could_not_save_job prepare_progress_step prepare_try_anyway_3'.split())
        detail |= set('prepare_incomplete prepare_unread_files prepare_32bit common_not_in_this_app_version prepare_finish_without_shaders prepare_pause_first_to_forget_or game_details common_copy_details prepare_forget_this_job prepare_delete_working_files prepare_delete_the_prepared_pack_too'.split())
        detail |= keys(between((MAIN/'PrepareText.java').read_text(), 'static String needsPreparing', 'private static final Pattern MISSING'))
        detail |= set('prepare_queue prepare_cancel_queued_name prepare_name_queued common_check_for_updates common_hide_details common_details common_play prepare_try_anyway common_prepare_again prepare_resume prepare_retry prepare_pause prepare_start settings_update'.split())
        detail |= set('prepare_deleting prepare_starting prepare_shaders_up_to_date prepare_shaders_up_to_date_nothing_3 game_update_shaders_2 prepare_update_shaders_builds_the_whole prepare_the_game_plays_now_on prepare_the_ones_it_has_stay game_older_shaders_update_text home_update_then_start home_built_so_far home_build_first home_not_all_built'.split())
        for lang, d in RES.items():
            pct = '١٠٠٪' if lang == 'values-ar' else '100 %'

            def check(place, width, spec, strings, factor=text, lang=lang):
                size, font, limit = spec
                em = (math.floor(width * unit) - 2) / (unit * size * factor)
                for string in strings:
                    n = rows(string, self.fonts[font][1], em)
                    if n > limit or '…' in string or '...' in string:
                        errors[place, lang, string, scale] = f'{w}x{h} {scale}x {lang} {place} {width:.0f} units {n}/{limit}: {string}'

            def fmt(key, value='98,765', d=d):
                if key == 'prepare_graphics_differ':
                    return d[key].replace('%1$s', 'The Long Journey Across the Northern Sea').replace('%2$s', '12.34.567')
                if key == 'prepare_android_stop':
                    return d[key].replace('%1$d', '2').replace('%2$s', '2.7')
                if key == 'err_could_not_save_job':
                    value = '/storage/emulated/0/Games/0111222233334444-work/ondevice/job.json (No space left)'
                if key == 'prepare_progress_archive':
                    return d[key].replace('%1$s', 'World_Environment_Grassland_017.pak').replace('%2$s', '12,345').replace('%3$s', '98,765')
                if key == 'prepare_progress_step':
                    return d[key].replace('%1$d', '4').replace('%2$d', '5')
                return re.sub(r'%\d+\$[ds]', value, d[key]).replace('%%', '%')

            tag_size = num(COVER, r'paint.setTextSize\(s.px\((\d+)\) \* s.text')
            pad, inset = map(int, match(COVER, r'room = w - s.px\((\d+)\) - 2 \* s.px\((\d+)'))
            for tag in (pct, d['groups_next'], d['groups_waiting']):
                width = tile - pad - 2*inset
                fitted = min(tag_size * text, width / sum(self.fonts['BOLD'][1][c] for c in tag))
                self.assertGreaterEqual(fitted, 9, (lang, tag))
                self.assertEqual(rows(tag, self.fonts['BOLD'][1], width/fitted + 1e-6), 1)
            check('ready notice', w-64, (14, 'BOLD', 2), [d[k] for k in ('groups_ready_to_play', 'job_incomplete', 'prepare_ready_u00b7_older_shaders')], scale)
            check('head', card-left-right, head, [d[k] for k in ('state_play', 'groups_ready')])
            active = [d[k] + ' · ' + pct for k in steps | compact] + [d[k] for k in other] + [fmt('groups_updating', pct)]
            check('card', card-left-right, says, active)
            updates = [d[k] for k in ('state_tap', 'state_after_game', 'state_soon', 'state_offer', 'game_update_shaders', 'home_shaders_need_one_update')]
            updates += [fmt('state_game_update_version', '12.34.567'), fmt('state_update_paused', pct), fmt('groups_updating', pct)]
            updates += [d[k] + ' · ' + pct for k in compact | {'prepare_check_graphics'}]
            home = active + updates + [d[k] for k in statuses] + [fmt('groups_played', '1,234 h 59 min')] + [d['state_play'] + ' · ' + s for s in updates]
            check('row', row, (title * num(COVER, r'LEAST = ([.\d]+)f'), 'BOLD', lines), home, 1)   # Cover shrinks a long state down to this
            check('chosen', chosen, words(HOME, 'line', wide), home)
            check('chosen action', min(chosen, num(HOME, r'main.setMinWidth\(s.px\((\d+)')) - 2*num(HOME, r'main = new Slab.Btn\(s, "", Skin.Kind.MAIN, 20, (\d+)') - 32,
                  (num(SLAB, r'Configuration\(Math.min\(px\((\d+)'), 'HEAVY', num(between(HOME, 'for (Slab.Btn b :', 'LinearLayout.LayoutParams rl'), r'b.setMaxLines\((\d+)')),
                  [d[k] for k in actions + ['groups_first', 'home_allow_file_access', 'common_details', 'common_prepare', 'common_prepare_again', 'common_prepare_shaders', 'home_continue_preparing']], 1)
            check('page', page, words(PAGE, 'lineText', wide), [fmt('groups_played', '1,234 h 59 min')])
            check('percent', work, words(WORK, 'percent', wide), [pct])
            # Slab.shrink buttons have a minimum auto-size, even on a controller with a letter chip.
            floor = num(SLAB, r'Configuration\(Math.min\(px\((\d+)')
            row_button = num(HOME, r'lp.width = s.px\((\d+)') - 2*num(HOME, r'Slab.Btn\(s, "", Skin.Kind.MAIN, 15, (\d+)')
            row_lines = num(between(HOME, 'private void rows(', 'private static final int ROOM'), r'b.setMaxLines\((\d+)')
            check('row action', row_button, (floor, 'BOLD', row_lines), [d[k] for k in actions + ['groups_first']], 1)
            btn = between(PAGE, 'Slab.Btn button(int i)', 'return x.btn;')
            side_pad = num(WORK, r'row.addView\(button\(i, (\d+)')
            btn_lines = num(btn, r'x.btn.setMaxLines\((\d+)')
            weight = num(WORK, r'ready \? 1 : 0\) \? ([.\d]+)f')
            space = num(WORK, r'lp.setMarginStart\(s.px\((\d+)')
            # Three visible actions at most. X/Y reserve one letter and the chip padding.
            width = (work - 2*space) / (weight + 2)
            check('work action', weight*width - 2*side_pad - 32, (floor, 'HEAVY', btn_lines), [d[k] for k in actions], 1)
            check('work play', width - 2*side_pad - 32, (floor, 'HEAVY', btn_lines), [d['common_play']], 1)
            check('work other', width - 2*side_pad, (floor, 'BOLD', btn_lines),
                  [d[k] for k in ('groups_options', 'common_details', 'home_more')], 1)
            side_pad = num(btn, r'return button\(i, (\d+)')
            check('page action', page - 2*side_pad - 32, (floor, 'HEAVY', btn_lines),
                  [fmt(k, pct) for k in ('groups_getting_ready', 'groups_paused', 'groups_updating', 'prepare_could_not_prepare', 'home_prepare_newer')] + [d[k] for k in steps | compact], 1)
            charge = between(WORK, 'static View charging(', 'return b;')
            size, pad = map(int, match(charge, r'Skin.Kind.ROW, (\d+), (\d+)'))
            track = num(SLAB, r'getIntrinsicWidth\(\) \{ return Math.round\((\d+)') + num(SLAB, r'track.getIntrinsicWidth\(\) \+ s.px\((\d+)')
            check('charging', min(work, row + constant(HOME, 'ROOM') + side) - 2*pad - track,
                  (size, 'BOLD', num(charge, r'b.setMaxLines\((\d+)')), [d['groups_charging']])
            errors_on_screen = keys(between((MAIN / 'PrepareText.java').read_text(), 'static String XLATE_MISMATCH_TEXT()', 'static String failedDetail('))
            errors_on_screen -= keys(between((MAIN / 'PrepareText.java').read_text(), 'static String ANYWAY_WARNING()', 'static String lower('))
            errors_on_screen |= {'prepare_gpu_failed', 'prepare_imported_changed', 'prepare_generated_split_missing',
                                 'prepare_imported_incomplete_shader_scan', 'common_not_in_this_app_version'}
            for field, labels in [('state', steps | reasons | other | errors_on_screen), ('once', ['groups_work_once','groups_work_play']), ('leave', ['groups_work_leave'])]:
                size, font, _ = words(WORK, field, wide)
                # These scroll. The limits here are readability budgets for individual messages.
                check(field, work, (size, font, 16 if field == 'state' else 7), [fmt(k) for k in labels])
            # Both sheet TextViews wrap without a line cap. Also exercise the joined lines, including
            # a slow step, a running file copy, and the reason and readings after a pause.
            letters = 1 if lang.split('-')[-1] in ('ar','ja','ko','ru','uk','rCN','rTW') else constant(UI, 'BARLOW')
            step = d['prepare_step_translating_shaders'] + ' · ' + d['settings_mb_of_mb'].replace('%1$s', '63,000').replace('%2$s', '100,000')
            step += ' (' + fmt('prepare_progress_step') + ')'
            check('sheet', panel, (body, 'SEMI', 48), [fmt(k) for k in detail] + [step, d['job_battery'] + '\n' + step, d['job_storage_help'] + '\n' + fmt('err_could_not_save_job')], scale*letters)
            check('detail', panel, (small, 'SEMI', 24), [fmt(k) for k in detail if k.startswith(('compute_', 'prepare_progress_'))], scale*letters)
            for key in keys((MAIN/'PrepareScreen.java').read_text()) - {'boot_hold_count'}:
                field = ('title' if key.endswith('_title') else 'note' if key.endswith('_note') and 'skip' not in key else
                         'skipNote' if key.endswith('skip_note') else 'prepareStep' if '_step_' in key else
                         'prepareSkip' if key.endswith(('skip', 'start_now')) else 'prepareLeft')
                width = min(w, note) if field == 'note' else w
                if field == 'prepareSkip':
                    width -= 2 * num(boot, r'int p = Math.round\((\d+)') * num(boot, r'skip.setPadding\((\d+)')
                    skin = between(SKIN, 'void waiting(', 'letters(column')
                    check('launch button', across - 2*num(skin, r'b.setPadding\(s.px\((\d+)'), (num(skin, r's.style\(b, (\d+)'), 'BOLD', 2), [d[key]])
                check('launch', width, (boot_sizes[field], 'HEAVY' if field == 'title' else 'BOLD', 9), [fmt(key, '120')], scale)
            check('launch percent', w, (boot_sizes['prepareCount'], 'BOLD', 1), [pct], scale)
            # Android owns notification geometry. Allow 128 dp for icon, margins and expand control.
            check('collapsed', w-128, (14, 'BOLD', 1), [d[k] for k in ('job_setup','job_wait','job_failed','job_hold','home_ready')], scale)
            full = [fmt('compute_short', '12.34 GB'), d['prepare_open_and_tap_play'], d['mods_build'], d['mods_play'], d['mods_busy'], fmt('err_could_not_save_job')]
            full += [fmt(k) for k in reasons | steps | errors_on_screen]
            full += [d[k] + ' · ' + fmt('prepare_progress_time_left', '12 h 55 min') for k in steps]
            full += [d[k] + ' · ' + fmt('prepare_still_working_last_update', '12 h 55 min') for k in steps]
            full += [d['job_storage_help'],
                     d['prepare_this_app_build_s_shader_transl'] + ' ' + d['prepare_of_the_app_or_report'],
                     d['prepare_preparing_stopped_while'] + d['prepare_step_translating_shaders'] + d['prepare_tap_retry_details_says_why']]
            check('expanded', w-80, (14, 'BOLD', 12), full, scale)


if __name__ == '__main__':
    unittest.main()

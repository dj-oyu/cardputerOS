#!/usr/bin/env python3
"""Write apps/chimera/ch_tables.c from a checkout of chimera-vocal-synth:

  python3 -I apps/chimera/tools/gen_tables.py <checkout>      (commit c485e8a4 was used)

- the calibrated vowels and consonants (crates/chimera/src/phonetics/*Targets.generated.json, MIT);
- the pronunciations of the words below from public/data/cmudict.txt.gz (CMUdict, BSD-2-Clause:
  LICENSE-cmudict.txt). Every other word is read by letter-to-sound rules, or from a whole CMUdict on the card.

It only reads the project's data; nothing of the project is run.
"""
import gzip
import json
import sys
from pathlib import Path

ARTIC = ["jaw", "tbX", "tbY", "ttX", "ttY", "ttCurl", "root", "lipAp", "lipProt", "lipWidth", "labiodental", "velum",
         "larynx", "epilarynx", "ventricular", "lateral", "dorsum"]
VOWEL = ["tbX", "tbY", "jaw", "lipAp", "lipProt", "lipWidth", "root", "larynx", "ttCurl", "ttX", "ttY"]
BODIES = ["male", "female", "child"]
# The words of the examples and songs, and common ones that the rules would misread
WORDS = """
hello can you hear me she sells sea shells by the sea shore every sound here is air moving through a throat quick
brown fox jumps over lazy dog breathe in out i am made of tongue and lips singing anywhere twinkle little star how
wonder what are daisy give your answer do i'm half crazy all for love it won't be stylish marriage can't afford
carriage but you'll look sweet upon seat bicycle built two up above world so high like diamond sky
the be to of and a in that have i it for not on with he as you do at this but his by from they we say her she or an
will my one all would there their what so up out if about who get which go me when make can like time no just him know
take people into year your good some could them see other than then now look only come its over think also back after
use two how our work first well way even new want because any these give day most us was is are were been has had did
said does done says where why again against always another around away before began begin behind being below between
both bring brought build built buy call came city close cold comes country cut dark dear done door down each earth
eight eighty eleven enough ever eye eyes face fall far father feel fifteen fifty find fine fire five forty four
fourteen friend friends full gave girl gone great green ground group grow hand happy hard head heart heard help high
hold home hope hot house hundred idea keep kind laugh learn leave left let life light listen live long lost love low
machine made many mean might million mind minute moment money moon morning mother mouth move moved much music must name
near need never next night nine nineteen ninety nothing number often old once open own part peace person place plan
play please point put question quiet rain read ready real really right river road room run same says school second sent
set seven seventeen seventy shall should show side sing sister six sixteen sixty sky sleep small something sometimes
song soon sorry south speak spring stand start still stop story street strong sun sure table talk tell ten thank thanks
thing things thirteen thirty those thought thousand three throat today together told tomorrow tonight too took top
toward town tree true try turn twelve twenty under until upon very voice voices wait walk warm watch water week welcome
went whole wide wild winter without woman women word words world write wrong yes yesterday young zero
apple baby beautiful bird black blue box boy bread break breath car card cat chair child children class clear clock
cloud coffee color computer cool dance danger deep different dinner dream drink drive dry early easy eat egg evening
family fast fish fly food foot forest forget game garden glass gold hair hat heavy horse hour human ice iron island
juice key king kitchen lake language late lion lips machine map milk mirror monkey mountain nose ocean office orange
paper park pencil phone picture pink pocket poor power radio red rice robot rose sad salt sea shine ship shoe short
shoulder silver simple singer skin smile snow soft son space speech square station stone storm summer sweet synthesizer
tea teacher teeth tiger train travel vocal wall white wind window wine wolf wood yellow zoo chimera pi raspberry
cardputer linux bluetooth battery keyboard screen speaker volume testing test
doesn't don't didn't isn't aren't wasn't couldn't wouldn't shouldn't let's that's what's i'll i've you're we're
they're it's he's she's
""".split()


def f(x):
    s = f"{x:.6g}"
    return (s if "." in s or "e" in s else s + ".0") + "f"


def main():
    up = Path(sys.argv[1])
    ph = up / "crates/chimera/src/phonetics"
    vowels = json.loads((ph / "vowelTargets.generated.json").read_text(encoding="utf-8"))
    cons = json.loads((ph / "consonantTargets.generated.json").read_text(encoding="utf-8"))
    words = {}
    with gzip.open(up / "public/data/cmudict.txt.gz", "rt", encoding="utf-8") as d:
        for line in d:
            w, tab, p = line.rstrip("\n").partition("\t")
            if tab:
                words[w] = p
    out = ["/* Generated by apps/chimera/tools/gen_tables.py from chimera-vocal-synth (MIT, (c) 2026 Jameson Hodge;",
           " * LICENSE-chimera.txt) and CMUdict (BSD-2-Clause; LICENSE-cmudict.txt). Do not edit. */",
           '#include "ch_phon.h"', "",
           "/* " + ", ".join(VOWEL) + " for the male, female and child body, and their F1 and F2 */",
           "const ch_vowel_row ch_vowel_table[] = {"]
    for v in vowels["male"]:
        rows = []
        formants = ", ".join("{" + ", ".join(str(round(x)) for x in (vowels[b].get(v) or vowels["male"][v])["formants"][:2])
                             + "}" for b in BODIES)
        for b in BODIES:
            a = (vowels[b].get(v) or vowels["male"][v])["artic"]
            rows.append("{" + ", ".join(f(a[k]) for k in VOWEL) + "}")
        out.append(f'    {{"{v}",\n     {{' + ",\n      ".join(rows) + f"}},\n     {{{formants}}}}},")
    out += ["};", f"const int ch_n_vowels = {len(vowels['male'])};", "",
            "/* the constriction's calibrated coordinate, for the male, female and child body */",
            "const ch_cal_row ch_cal_table[] = {"]
    for c in cons["male"]:
        (key, _), = cons["male"][c].items()
        out.append(f'    {{"{c}", {ARTIC.index(key)}, {{{", ".join(f(cons[b][c][key]) for b in BODIES)}}}}},')
    out += ["};", f"const int ch_n_cal = {len(cons['male'])};", "", "/* word, a tab, its ARPAbet phones; sorted */",
            "const char *const ch_words[] = {"]
    pick = sorted(set(w for w in WORDS if w in words))
    print("not in CMUdict, so read by rules:", " ".join(sorted(set(WORDS) - set(pick))))
    out += [f'    "{w}\\t{words[w]}",' for w in pick]
    out += ["};", f"const int ch_n_words = {len(pick)};", ""]
    (Path(__file__).resolve().parent.parent / "ch_tables.c").write_text("\n".join(out), encoding="utf-8", newline="\n")


main()

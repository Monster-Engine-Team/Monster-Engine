---
name: research-first
description: How to research a technique or a real-world value before building on it - what to look for, which sources count, licences, how to write it down and turn it into a decision. Use it before implementing or replacing a rendering, lighting, physics, animation or audio method, before setting any physical quantity (light, sound, mass, speed, distance), when an approach has failed twice, and when someone asks in any language for research, the state of the art, papers, references or how other engines do something.
---

# Research first

Read before building when the method is new here, when a number stands for something real, or when two attempts have failed. A small fix
whose cause is known needs none of this.

If the owner has limited the use of the internet, or asked to be asked, ask first and say what you will look for. Asked for
research only: deliver the research and change no code.

## 1. The question

Write one sentence with the problem, the limits (ms on which card, moving lights or not, scene size) and what the answer decides. Then
look at what the engine does today, in the code and in `docs/`: often the method is there with a fault, and the research is
about the fault.

## 2. Sources

In this order:

1. The paper itself and its authors' code, slides or talk (SIGGRAPH, GDC, JCGT, EGSR, I3D).
2. Documentation of engines that ship it, and talks by the people who made it.
3. A working implementation with pictures and timings, under a licence that is known.
4. Articles and videos: to find the first three, not as proof.

- Open the source. A search result's summary is not a source.
- Look for what came after: a correction, a follow-up paper, people who say why they dropped it.
- Two sources that agree because one copied the other count as one.
- Note the date, and the hardware and resolution behind each timing. A number without them cannot be compared.
- Not found is an answer. Write "no public source" and where you looked. Never fill the gap from memory.

## 3. Licences

The engine is public. Before opening someone's source code, read its licence:

- Ideas and published methods can be used. Code only when its licence allows it here, with its notice kept.
- When the licence forbids it, whoever writes the engine's part does not read that code. Work from papers and documentation.
- Leaked or confidential material is never opened or used, however useful.
- The same for models, textures and sounds: licence first, `LICENSE.txt` beside the file.

## 4. Real values

Light (lux, candela, nits, EV), sound (dB, Hz), bodies and vehicles (kg, m/s, m): find the measured value before setting one. Values
tuned by eye drift apart until nothing agrees.

Keep value, unit, conditions and source together: "overcast noon, 10,000 lux on the ground". Give the range when sources differ. In code it is
a named constant with its unit and where it came from. Convert once, in one place, to the engine's units (`docs/renderer/Lighting.md`).

Images are references for proportion and character, not for absolute brightness. Use the ones the owner gave before looking for others.

## 5. Write it down

A page in `docs/notes/`, short enough to be read:

- the question and the answer, first;
- the candidates in a table: how it works in a line, quality, cost with its hardware, limits, licence, source;
- what the engine has today and what is missing against each;
- what is known, what is a guess, and what was not found;
- the recommendation and the cheapest test that could prove it wrong.

The research is done when the next source changes nothing in the table.

## 6. From reading to building

- Build it alone first, in a small scene with a known answer, as the source describes it. Improve it only once it gives the source's
  result. Changing both at once hides whose fault it is.
- Use nothing of an older attempt in that scene.
- Follow the design whole: the data it stores, its passes, its filters. A part left out to save work is often what made it work. If one
  cannot be done, say so before going on.
- Compare with the reference (the `light-truth` skill for light), then decide: in, or out with the reason written in the note.

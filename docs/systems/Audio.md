# Audio

3D sound on OpenAL Soft: positions, Doppler, distance falloff, filters, reverb, HRTF on headphones.

## Start it

The engine does not start audio by itself. Do it once in your layer:

```cpp
#include "engine/audio/AudioSystem.h"
#include "engine/audio/AudioManager.h"

void OnAttach() override {
    se::AudioSystem::Initialise();                 // 64 voices, HRTF auto
}
void OnDetach() override {
    se::AudioSystem::Destroy();
}
void OnUpdate(float dt) override {
    auto* audio = se::AudioSystem::GetAudioSystem();   // null if no device
    if (!audio) return;
    audio->SetListener(camPos, camForward);            // where the ears are
    audio->Update(dt);                                 // call every frame
}
```

## Play a sound

```cpp
const se::AudioClip* boom = se::AudioManager::Load("assets/sounds/boom.wav");   // .wav or .ogg, mono by default

se::SoundDesc s;
s.clip     = boom;
s.position = {10.0f, 0.0f, -4.0f};
s.volume   = 0.8f;
s.pitch    = 1.0f;
s.maxDistance = 200.0f;
se::SoundId id = audio->Play(s);
```

Use `.ogg` (Vorbis) for music and long sounds: about a tenth of the size of `.wav`. Both are decoded whole into memory when loaded, so short sounds gain little.

Mono clips are placed in 3D. Load with `mono = false` for music and UI (then also set `s.relative = true` and `s.attenuate = false`).

Change it while it plays:

```cpp
audio->SetPosition(id, carPos, carVelocity);   // velocity gives Doppler
audio->SetVolume(id, 0.5f);
audio->SetPitch(id, 1.0f + rpm / 8000.0f);
audio->SetLowpass(id, 0.3f);                   // muffled (behind a wall)
audio->Stop(id);
```

`SoundDesc` fields worth knowing:

| Field | Default | Use |
|-------|---------|-----|
| `loop` | false | Engines, ambience. |
| `delay` | 0 | Seconds before it starts: thunder after lightning. |
| `referenceDistance` / `maxDistance` / `rolloff` | 1 / 100 / 1 | Distance falloff. |
| `bands` | (1,1,1) | Low, mid, high gain: occlusion by band. |
| `reverbSend` | 1 | How much goes into the room reverb. |
| `priority` | 0 | Who keeps a voice when all 64 are busy. |

## Rooms: reverb

```cpp
se::ReverbDesc hall;
hall.gain      = 0.6f;
hall.decayTime = 2.5f;      // seconds to fall 60 dB
audio->SetReverb(hall);     // moves there over 0.25 s; SetReverb(hall, true) jumps
```

`gain = 0` is open air.

## Baked acoustics

`se::acoustics::Field::Bake(rayFn, settings)` (`AcousticField.h`) traces sound bounces through a level once: probes on walkable floors, rays bounced by surface material. In play, `Around(at, rayFn)` returns the nearest probes for occlusion and reverb. `Save` / `Load` cache the bake.

## Other

- `audio->SetMasterVolume(0.7f)`, `SetMuted(true)`, `StopAll()`.
- `AudioEmitter`: one voice owned by an object: `SetClip`, `SetPosition`, `Play`, `Stop`.
- `AudioOptions{.loopback = true}` renders to memory, no device: for tests.

Headers: `engine/audio/*.h`.

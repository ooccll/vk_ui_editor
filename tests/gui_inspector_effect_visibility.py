"""Check Creator-style Light and ParticleSystem property visibility in ImGui."""
import argparse
import json
import re
from pathlib import Path

import gui_inspector_edit as gui


def assert_visibility(report, visible, hidden):
    rows = report['propertyLabels']
    missing = [key for key in visible if f'2:/{key}:label' not in rows]
    extra = [key for key in hidden if f'2:/{key}:label' in rows]
    assert not missing and not extra, {'missing': missing, 'extra': extra}


def select(frame, key, option):
    return gui.click(frame, f'2:/{key}') + gui.click(frame + 3, f'2:/{key}:option:{option}')


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--exe', type=Path, default=gui.ROOT / 'gui_imgui/build/vk_ui_editor_debug.exe')
    args = parser.parse_args()
    gui.OUT = gui.ROOT / 'tests/out/inspector_effect_visibility'
    gui.PROJECT = gui.OUT / 'project'
    gui.PREFABS = gui.PROJECT / 'assets/Prefab'
    gui.PREFABS.mkdir(parents=True, exist_ok=True)
    text = (gui.ROOT / 'gui_imgui/inspector_schema_data.h').read_text(encoding='utf-8')
    catalog = {c['type']: c['defaults'] for c in json.loads(re.search(r'R"COMPS\((.*)\)COMPS"', text).group(1))}

    def check(name, type_, data, visible, hidden, actions=(), changes=None, frames=10):
        component = {**data, '__type__': type_, 'node': gui.ref(1)}
        node = gui.node('Effects', components=(2,))
        prefab = [{'__type__': 'cc.Prefab', 'data': gui.ref(1)}, node, component]
        report, before, after = gui.run(args.exe, name, actions=actions, data=prefab, frames=frames)
        assert before == after
        assert report['document'] == [*prefab[:2], {**component, **(changes or {})}]
        assert report['dirty'] == bool(changes) and report['canUndo'] == bool(changes)
        assert_visibility(report, visible, hidden)

    light_color = {'__type__': 'cc.Color', 'r': 210, 'g': 200, 'b': 150, 'a': 255}
    light_data = {'_color': light_color, '_intensity': 0.6, '_range': 120,
                  '_spotAngle': 22, '_spotExp': 3, '_shadowResolution': 128,
                  '_shadowDarkness': 0.2, '_shadowMinDepth': 2, '_shadowMaxDepth': 320,
                  '_shadowFrustumSize': 256, '_enabled': True}
    light_common = {'_type', '_color', '_intensity'}
    shadow = {'_shadowResolution', '_shadowDarkness', '_shadowMinDepth', '_shadowMaxDepth'}
    varying = shadow | {'_range', '_spotAngle', '_spotExp', '_shadowType', '_shadowFrustumSize'}
    for light_type, shadow_type, expected in [
        (0, 0, {'_shadowType'}),
        (0, 2, shadow | {'_shadowType', '_shadowFrustumSize'}),
        (1, 2, shadow | {'_range', '_shadowType'}),
        (2, 4, shadow | {'_range', '_spotAngle', '_spotExp', '_shadowType'}),
        (3, 0, set()),
        (3, 2, shadow),
    ]:
        check(f'light_{light_type}_{shadow_type}', 'cc.Light',
              {**light_data, '_type': light_type, '_shadowType': shadow_type},
              light_common | expected, varying - expected)
    point_no_shadow = {'_range', '_shadowType'}
    check('light_change_mode_and_shadow', 'cc.Light', {**light_data, '_type': 0, '_shadowType': 2},
          light_common | point_no_shadow, varying - point_no_shadow,
          actions=gui.click(2, '1:section') + select(5, '_type', 'POINT') + select(13, '_shadowType', 'NONE'),
          changes={'_type': 1, '_shadowType': 0}, frames=22)

    gravity = {'gravity', 'speed', 'speedVar', 'tangentialAccel', 'tangentialAccelVar',
               'radialAccel', 'radialAccelVar', 'rotationIsDir'}
    radius = {'startRadius', 'startRadiusVar', 'endRadius', 'endRadiusVar', 'rotatePerS', 'rotatePerSVar'}
    custom = {'_spriteFrame', 'duration', 'emissionRate', 'life', 'lifeVar', 'totalParticles',
              '_startColor', '_startColorVar', '_endColor', '_endColorVar', 'angle', 'angleVar',
              'startSize', 'startSizeVar', 'endSize', 'endSizeVar', 'startSpin', 'startSpinVar',
              'endSpin', 'endSpinVar', 'posVar', '_positionType', 'emitterMode', '_srcBlendFactor', '_dstBlendFactor'}
    particle_common = {'_custom', '_file', '_N$preview', 'playOnLoad', 'autoRemoveOnFinish'}
    defaults = catalog['cc.ParticleSystem']
    check('particle_default', 'cc.ParticleSystem', defaults, particle_common, custom | gravity | radius)

    # Keep non-default values in the hidden groups so each transition also checks data retention.
    values = {**defaults, '_file': {'__uuid__': '40000000-0000-4000-8000-000000000001'},
              '_custom': False, 'emitterMode': 0, 'speed': 45.5, 'startRadius': 17.25,
              '_dstBlendFactor': 1}
    edit = gui.click(2, '1:section') + gui.click(5, '2:/_custom')
    check('particle_enable_custom', 'cc.ParticleSystem', values, particle_common | custom | gravity, radius,
          actions=edit, changes={'_custom': True}, frames=14)
    edit += [{'frame': 12, 'op': 'scroll', 'y': 420}] + select(16, 'emitterMode', 'RADIUS')
    check('particle_change_emitter', 'cc.ParticleSystem', values, particle_common | custom | radius, gravity,
          actions=edit, changes={'_custom': True, 'emitterMode': 1}, frames=25)
    check('particle_undo_emitter', 'cc.ParticleSystem', values, particle_common | custom | gravity, radius,
          actions=edit + [{'frame': 24, 'op': 'undo'}], changes={'_custom': True}, frames=30)

    # Creator treats the deserialized legacy wrapper as a truthy object.
    legacy = {**values, '_custom': {'custom': False}}
    check('particle_legacy_custom', 'cc.ParticleSystem', legacy, particle_common | custom | gravity, radius)
    toggle_legacy = gui.click(2, '1:section') + gui.click(5, '2:/_custom')
    check('particle_legacy_off', 'cc.ParticleSystem', legacy, particle_common, custom | gravity | radius,
          actions=toggle_legacy, changes={'_custom': False})
    check('particle_legacy_undo', 'cc.ParticleSystem', legacy, particle_common | custom | gravity, radius,
          actions=toggle_legacy + [{'frame': 10, 'op': 'undo'}], frames=16)
    check('particle_unrecognized_emitter', 'cc.ParticleSystem', {**values, '_custom': True, 'emitterMode': 99},
          particle_common | custom, gravity | radius)
    print('PASS Light and ParticleSystem property visibility, input transitions and unchanged stored values')


if __name__ == '__main__':
    main()

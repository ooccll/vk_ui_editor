"""Run the original Creator exporter only in an isolated historical restore."""
import argparse
import hashlib
import io
import json
import os
import shutil
import subprocess
import tarfile
import uuid
from pathlib import Path

from gpu_engine_baseline import compare_png, sha256, write_json


def copy_historical_exporter(source, destination, expected_hash, history_root):
    """Use the actual archived package, never patch current behavior to fit pixels."""
    # A matching snapshot helper alone does not certify the working copy's
    # scene-script.js. Select the complete archived package even if it matches.
    package = "tools/prefab_preview/cocos_exporter/prefab-png-exporter"
    def git(*arguments):
        return subprocess.check_output(["git", "-C", str(history_root), *arguments], stderr=subprocess.PIPE)
    commits = git("log", "--all", "--format=%H", "--", package + "/static-snapshot.js").decode().splitlines()
    for commit in commits:
        snapshot = git("show", commit + ":" + package + "/static-snapshot.js")
        if hashlib.sha256(snapshot).hexdigest() != expected_hash:
            continue
        archive = git("archive", "--format=tar", commit + ":" + package)
        destination.mkdir(parents=True)
        with tarfile.open(fileobj=io.BytesIO(archive)) as stream:
            stream.extractall(destination, filter="data")
        if sha256(destination / "static-snapshot.js") != expected_hash:
            raise ValueError("Archived exporter hash mismatch")
        return {"repository": str(history_root), "commit": commit, "package": package, "snapshotSha256": expected_hash}
    raise ValueError("No historical exporter matches snapshot hash " + expected_hash)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--restore-root", type=Path, required=True)
    parser.add_argument("--reference-root", type=Path, default=Path("M:/png"))
    parser.add_argument("--creator", type=Path, default=Path("C:/ProgramData/cocos/editors/Creator/2.4.9/CocosCreator.exe"))
    parser.add_argument("--engine", type=Path, default=Path("G:/HD/sword3-products/tools/CocosCreator/engine"))
    parser.add_argument("--exporter", type=Path, default=Path("G:/HD/sword3-products/tools/CocosCreator/project/packages/prefab-png-exporter"))
    parser.add_argument("--exporter-history-root", type=Path, default=Path(__file__).resolve().parents[3])
    parser.add_argument("--capture-text", action="store_true", help="Capture original Label canvases without changing rendering")
    parser.add_argument("--capture-textures", action="store_true", help="Read original GPU texture storage for sampling diagnosis")
    parser.add_argument("--capture-gpu-state", action="store_true", help="Record the original final draw's shader uniforms")
    args = parser.parse_args()
    base = args.restore_root.resolve()
    restored = json.loads((base / "restore.json").read_text(encoding="utf-8"))
    if restored.get("error") or restored.get("missing"):
        parser.error("Restore has unresolved resources")
    prefab_root = Path(restored["prefabRoot"]).resolve()
    project = base / "game/tools/CocosCreator/project"
    if prefab_root != project / "assets/Prefab":
        parser.error("Restore manifest must point to its own isolated project")
    for protected in (args.reference_root.resolve(), args.engine.resolve(), args.exporter.resolve(), args.creator.resolve().parent):
        if protected == base or protected in base.parents:
            parser.error("Restore root must be outside engine, exporter, application and references")
    # Do not silently replay with already modified restoration inputs.
    for record in restored["files"]:
        file = (base / "game" / record["path"]).resolve()
        if base not in file.parents or sha256(file) != record["sha256"]:
            parser.error("Restored input hash mismatch: " + record["path"])
    snapshot = Path(restored["snapshot"]).resolve()
    state = json.loads(snapshot.read_text(encoding="utf-8-sig"))
    if sha256(snapshot) != restored["snapshotSha256"]:
        parser.error("Snapshot changed since restoration")
    reference_root = args.reference_root.resolve()
    relative = snapshot.relative_to(reference_root).as_posix().removesuffix(".state.json")
    replay_root = base / "engine-replay"
    if replay_root.exists():
        parser.error("Replay already exists; use a fresh historical restore")
    replay_root.mkdir()
    for folder in ("settings", "local", "packages"):
        (project / folder).mkdir(exist_ok=True)
    write_json(project / "project.json", {"engine": "cocos-creator-js", "packages": "packages",
               "name": "HistoricalGpuReplay", "id": str(uuid.uuid4()), "version": "2.4.9", "isNew": False})
    write_json(project / "settings/project.json", {"group-list": ["default"], "collision-matrix": [[True]],
               "design-resolution-width": state["width"], "design-resolution-height": state["height"],
               "fit-width": True, "fit-height": True, "excluded-modules": [], "migrate-history": ["cloud-function"]})
    write_json(project / "local/settings.json", {"use-global-engine-setting": False,
               "use-default-js-engine": False, "js-engine-path": str(args.engine.resolve()), "use-default-cpp-engine": True})
    for name in ("UIAtlas2", "Texture"):
        source = base / "game/client/mui" / name
        if source.exists():
            shutil.copytree(source, project / "assets" / name)
    exporter_provenance = copy_historical_exporter(args.exporter.resolve(), project / "packages/prefab-png-exporter",
        state["exporter"]["snapshotSha256"], args.exporter_history_root.resolve())
    write_json(replay_root / "exporter-provenance.json", exporter_provenance)
    if args.capture_text or args.capture_textures or args.capture_gpu_state:
        # Instrument only this disposable exporter copy, after snapshot capture
        # and before camera render. No engine method or source exporter is patched.
        scene_script = project / "packages/prefab-png-exporter/scene-script.js"
        original = scene_script.read_text(encoding="utf-8")
        marker = "            stage = 'render-camera';"
        if original.count(marker) != 1:
            parser.error("Unsupported exporter capture hook")
        capture = r'''
            if (args.textOutputDir && snapshot) {
              Fs.mkdirSync(args.textOutputDir, {recursive:true});
              const {encodeRgbaPng} = require('./png-encoder');
              const records=[];
              const visit=node=>{
                const observed=snapshot.nodes.find(item=>item.uuid===node.uuid);
                for(const comp of node.getComponents(cc.Label)) {
                  const canvas=comp._assemblerData && comp._assemblerData.canvas;
                  if(!canvas || !canvas.width || !canvas.height || !observed || observed.sourceId===null)continue;
                  const pixels=canvas.getContext('2d').getImageData(0,0,canvas.width,canvas.height).data;
                  const file=args.textOutputDir+'/'+observed.sourceId+'.png';
                  Fs.writeFileSync(file,encodeRgbaPng(canvas.width,canvas.height,pixels));
                  records.push({sourceId:observed.sourceId,path:observed.path,file});
                }
                for(const child of node.children)visit(child);
              };
              visit(context.root);
              Fs.writeFileSync(args.textOutputDir+'/index.json',JSON.stringify(records,null,2));
            }
'''
        capture += r'''
            if (args.textureOutputDir && snapshot) {
              Fs.mkdirSync(args.textureOutputDir,{recursive:true});
              const {encodeRgbaPng}=require('./png-encoder');
              const gl=cc.renderer.device._gl,seen=new Set(),records=[];
              const captureTexture=texture=>{
                if(!texture || seen.has(texture))return;
                seen.add(texture);
                const implementation=texture.getImpl();
                const width=texture.width,height=texture.height;
                if(!implementation || !implementation._glID || !width || !height)return;
                const previous=gl.getParameter(gl.FRAMEBUFFER_BINDING);
                const framebuffer=gl.createFramebuffer();
                try {
                  gl.bindFramebuffer(gl.FRAMEBUFFER,framebuffer);
                  gl.framebufferTexture2D(gl.FRAMEBUFFER,gl.COLOR_ATTACHMENT0,gl.TEXTURE_2D,implementation._glID,0);
                  if(gl.checkFramebufferStatus(gl.FRAMEBUFFER)!==gl.FRAMEBUFFER_COMPLETE)throw new Error('Source texture cannot be attached for readback');
                  const pixels=new Uint8Array(width*height*4);
                  gl.readPixels(0,0,width,height,gl.RGBA,gl.UNSIGNED_BYTE,pixels);
                  const name=String(texture._uuid||records.length).replace(/[^a-zA-Z0-9_-]/g,'_');
                  const file=args.textureOutputDir+'/'+name+'.png';
                  Fs.writeFileSync(file,encodeRgbaPng(width,height,pixels));
                  records.push({uuid:texture._uuid,width,height,file,nativeUrl:texture.nativeUrl});
                } finally {
                  gl.bindFramebuffer(gl.FRAMEBUFFER,previous);gl.deleteFramebuffer(framebuffer);
                }
              };
              const visit=node=>{
                for(const comp of node.getComponents(cc.Sprite))if(comp.spriteFrame)captureTexture(comp.spriteFrame.getTexture());
                for(const comp of node.getComponents(cc.Mask))if(comp.spriteFrame)captureTexture(comp.spriteFrame.getTexture());
                for(const child of node.children)visit(child);
              };
              visit(context.root);
              Fs.writeFileSync(args.textureOutputDir+'/index.json',JSON.stringify(records,null,2));
            }
'''
        scene_script.write_text(original.replace(marker, capture + marker), encoding="utf-8")
        if args.capture_gpu_state:
            source = scene_script.read_text(encoding="utf-8")
            marker = "            stage = 'read-pixels';"
            if source.count(marker) != 1:
                parser.error("Unsupported exporter GPU state hook")
            capture = r'''
            if(args.gpuStatePath) {
              const gl=cc.renderer.device._gl,program=gl.getParameter(gl.CURRENT_PROGRAM),uniforms={};
              if(program)for(let i=0;i<gl.getProgramParameter(program,gl.ACTIVE_UNIFORMS);++i) {
                const info=gl.getActiveUniform(program,i),value=gl.getUniform(program,gl.getUniformLocation(program,info.name));
                uniforms[info.name]=ArrayBuffer.isView(value)?Array.from(value):value;
              }
              const debug=gl.getExtension('WEBGL_debug_renderer_info');
              const shaderDebug=gl.getExtension('WEBGL_debug_shaders');
              const shaders=program?(gl.getAttachedShaders(program)||[]).map(shader=>({
                type:gl.getShaderParameter(shader,gl.SHADER_TYPE),source:gl.getShaderSource(shader),
                translated:shaderDebug?shaderDebug.getTranslatedShaderSource(shader):null
              })):[];
              Fs.writeFileSync(args.gpuStatePath,JSON.stringify({uniforms,viewport:Array.from(gl.getParameter(gl.VIEWPORT)),
                shaders,blendEnabled:gl.isEnabled(gl.BLEND),
                blend:[gl.BLEND_SRC_RGB,gl.BLEND_DST_RGB,gl.BLEND_SRC_ALPHA,gl.BLEND_DST_ALPHA,
                       gl.BLEND_EQUATION_RGB,gl.BLEND_EQUATION_ALPHA].map(key=>gl.getParameter(key)),
                renderer:debug?gl.getParameter(debug.UNMASKED_RENDERER_WEBGL):gl.getParameter(gl.RENDERER)},null,2));
            }
'''
            scene_script.write_text(source.replace(marker, capture + marker), encoding="utf-8")
    controller = project / "packages/replay-controller"
    controller.mkdir()
    write_json(controller / "package.json", {"name": "replay-controller", "version": "1.0.0", "main": "main.js"})
    shutil.copyfile(Path(__file__).with_name("creator_replay_controller.js"), controller / "main.js")
    output_png = replay_root / (relative + ".png")
    output_png.parent.mkdir(parents=True, exist_ok=True)
    output_state = output_png.with_suffix(".state.json")
    request = {"prefabUuid": state["prefabUuid"], "prefabPath": str(prefab_root / (relative + ".prefab")),
               "rawPath": str(replay_root / "pixels.rgba"), "statePath": str(output_state),
               "outputPng": str(output_png), "result": str(replay_root / "result.json"),
               "width": state["width"], "height": state["height"]}
    if args.capture_text:
        request["textOutputDir"] = str(replay_root / "text")
    if args.capture_textures:
        request["textureOutputDir"] = str(replay_root / "textures")
    if args.capture_gpu_state:
        request["gpuStatePath"] = str(replay_root / "gpu-state.json")
    write_json(replay_root / "request.json", request)
    environment = dict(os.environ)
    environment.pop("ELECTRON_RUN_AS_NODE", None)
    environment["GPU_REPLAY_REQUEST"] = str(replay_root / "request.json")
    with (replay_root / "stdout.log").open("wb") as stdout, (replay_root / "stderr.log").open("wb") as stderr:
        process = subprocess.Popen([str(args.creator), "--path", str(project), "--nologin", "--logfile", str(replay_root / "creator.log")],
                                   env=environment, stdout=stdout, stderr=stderr, creationflags=subprocess.CREATE_NO_WINDOW)
        try:
            exit_code = process.wait(timeout=150)
        except subprocess.TimeoutExpired:
            subprocess.run(["taskkill", "/PID", str(process.pid), "/T", "/F"], capture_output=True, timeout=15)
            exit_code = "timeout"
    fingerprint_matches = False
    if output_state.is_file():
        generated = json.loads(output_state.read_text(encoding="utf-8-sig"))
        fingerprint_matches = generated.get("engine") == state.get("engine")
    comparison = compare_png(reference_root / (relative + ".png"), output_png)
    result = {"exitCode": exit_code, "engineFingerprintsMatch": fingerprint_matches, "pixels": comparison,
              "relative": relative + ".png", "referenceSha256": sha256(reference_root / (relative + ".png")),
              "snapshotSha256": sha256(snapshot),
              "exactReplay": exit_code == 0 and fingerprint_matches and comparison["exact"],
              "replayRoot": str(replay_root), "creatorSha256": sha256(args.creator),
              "exporterSnapshotSha256": exporter_provenance["snapshotSha256"], "exporterProvenance": exporter_provenance}
    write_json(replay_root / "verification.json", result)
    print(json.dumps(result, ensure_ascii=False, indent=2))
    return 0 if result["exactReplay"] else 1


if __name__ == "__main__":
    raise SystemExit(main())

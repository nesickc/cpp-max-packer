import { useEffect, useRef, useState } from 'react';
import * as THREE from 'three';
import { OrbitControls } from 'three/addons/controls/OrbitControls.js';
import { PLYLoader } from 'three/addons/loaders/PLYLoader.js';
import type { Desktop, Results } from './generated/contracts';
import { bridge } from './bridge';
import { packingMesh } from './transforms';

interface Props {
  mode: 'object' | 'result';
  preview: Desktop.ImportedObject['preview'];
  envelopePreview?: Desktop.ImportedObject['preview'];
  placements: Results.Placement[];
  dimensions: [number, number, number];
  hidden: ReadonlySet<string>;
  selected: string | null;
  onSelect: (id: string | null) => void;
  // Set to a function returning the current view as PNG bytes, or null without a 3D view.
  snapshot?: { current: () => Uint8Array | null };
}

interface ViewUpdates {
  instances: () => void;
  dimensions: () => void;
  appearance: () => void;
  projection: () => void;
  preview: (descriptor: Props['preview']) => () => void;
  envelope: (descriptor: Props['preview']) => () => void;
}

export function Viewer({ mode, preview, envelopePreview, placements, dimensions, hidden, selected, onSelect, snapshot }: Props) {
  const host = useRef<HTMLDivElement>(null);
  const fitAction = useRef<() => void>(() => {});
  const [error, setError] = useState<string | null>(null);
  const [loading, setLoading] = useState(false);
  const [envelopeLoading, setEnvelopeLoading] = useState(false);
  const [geometryView, setGeometryView] = useState<'original'|'envelope'|'overlay'>('overlay');
  const [clip, setClip] = useState(100);
  const [opacity, setOpacity] = useState(12);
  const [orthographic, setOrthographic] = useState(false);
  const latest = useRef({ placements, dimensions, hidden, selected, onSelect, clip, opacity, orthographic, geometryView });
  latest.current = { placements, dimensions, hidden, selected, onSelect, clip, opacity, orthographic, geometryView };
  const updates = useRef<ViewUpdates | null>(null);

  // Own the GPU resources for the mounted viewport. Progress snapshots and
  // inspection controls update this scene without restarting its async load.
  useEffect(() => {
    const element = host.current!;
    let renderer: THREE.WebGLRenderer;
    setError(null);
    try { renderer = new THREE.WebGLRenderer({ antialias: true, alpha: true }); }
    catch { setError('3D acceleration is unavailable. Packing, project actions and export remain available.'); return; }
    renderer.setPixelRatio(Math.min(window.devicePixelRatio, 2));
    renderer.localClippingEnabled = true;
    element.appendChild(renderer.domElement);
    const scene = new THREE.Scene();
    let [w, d, h] = latest.current.dimensions;
    let size = Math.max(w, d, h, 1);
    let camera: THREE.PerspectiveCamera | THREE.OrthographicCamera = new THREE.PerspectiveCamera(42, 1, .01, size * 100);
    camera.up.set(0, 0, 1);
    const controls = new OrbitControls<THREE.PerspectiveCamera | THREE.OrthographicCamera>(camera, renderer.domElement);
    controls.enableDamping = true;
    controls.maxDistance = size * 20;
    controls.minDistance = size * .01;
    const fit = () => { controls.target.set(w / 2, d / 2, h / 2); camera.position.set(w / 2 + size * 1.7, d / 2 - size * 2.1, h / 2 + size * 1.5); camera.zoom = 1; camera.lookAt(controls.target); camera.updateProjectionMatrix(); controls.update(); invalidate(); };
    scene.add(new THREE.HemisphereLight('#eefaff', '#35464e', 2.7));
    const light = new THREE.DirectionalLight('#ffffff', 3); light.position.set(size, -size, size * 3); scene.add(light);
    const boxGeometry = new THREE.BoxGeometry(1, 1, 1);
    const boxMaterial = new THREE.MeshBasicMaterial({ color: '#7d9cb5', transparent: true, opacity: latest.current.opacity / 100, side: THREE.DoubleSide, depthWrite: false });
    const box = new THREE.Mesh(boxGeometry, boxMaterial); box.renderOrder = 2; scene.add(box);
    const edgesGeometry = new THREE.EdgesGeometry(boxGeometry);
    const edgesMaterial = new THREE.LineBasicMaterial({ color: '#8cacc5', transparent: true, opacity: .52 });
    const edges = new THREE.LineSegments(edgesGeometry, edgesMaterial); scene.add(edges);
    const grid = new THREE.GridHelper(1, 20, '#3b6472', '#213443'); grid.rotation.x = Math.PI / 2; scene.add(grid);
    const axes = new THREE.AxesHelper(1); scene.add(axes);
    const plane = new THREE.Plane(new THREE.Vector3(0, 0, -1), h);
    const raycaster = new THREE.Raycaster();
    let mesh: THREE.InstancedMesh | null = null;
    let geometry: THREE.BufferGeometry | null = null;
    let envelopeGeometry: THREE.BufferGeometry | null = null;
    let envelopeMesh: THREE.InstancedMesh | null = null;
    let ids: string[] = [];
    // Meshes asked for and not yet installed: until then the view is not the packing.
    const waiting = { preview: false, envelope: false };
    let disposed = false;
    let failed = false;
    let frame: number | null = null;
    function invalidate() {
      if (!disposed && !failed && frame === null) frame = requestAnimationFrame(draw);
    }
    function draw() {
      frame = null;
      if (disposed || failed) return;
      try {
        // OrbitControls emits change while damping moves the camera. Its
        // update result schedules the final settling frame, then we go idle.
        const moving = controls.update(); renderer.render(scene, camera);
        if (moving) invalidate();
      } catch (e) {
        failed = true;
        if (frame !== null) cancelAnimationFrame(frame); frame = null;
        setError(`3D rendering unavailable: ${String(e)}. Packing, project actions and export remain available.`);
      }
    }
    controls.addEventListener('change', invalidate);
    const clearMesh = () => {
      if (mesh) { scene.remove(mesh); mesh.dispose(); (mesh.material as THREE.Material).dispose(); mesh = null; }
      if (envelopeMesh) { scene.remove(envelopeMesh); envelopeMesh.dispose(); (envelopeMesh.material as THREE.Material).dispose(); envelopeMesh=null; }
      ids = [];
    };
    const appearance = () => {
      plane.constant = h * latest.current.clip / 100; boxMaterial.opacity = latest.current.opacity / 100;
      ids.forEach((id, i) => { mesh?.setColorAt(i, new THREE.Color(id === latest.current.selected ? '#ffbb6b' : '#52caba')); envelopeMesh?.setColorAt(i,new THREE.Color(id===latest.current.selected?'#ffbb6b':'#c08cff')); });
      if (mesh) mesh.visible = !envelopeMesh || latest.current.geometryView !== 'envelope';
      if (envelopeMesh) {
        envelopeMesh.visible = latest.current.geometryView !== 'original';
        const material=envelopeMesh.material as THREE.MeshStandardMaterial;
        material.color.set('#ffffff');
        material.wireframe=latest.current.geometryView==='overlay';
        material.transparent=material.wireframe; material.opacity=material.wireframe?.4:1;
        material.depthWrite=!material.wireframe;
        if (envelopeMesh.instanceColor) envelopeMesh.instanceColor.needsUpdate=true;
      }
      if (mesh?.instanceColor) mesh.instanceColor.needsUpdate = true;
      invalidate();
    };
    const instances = () => {
      clearMesh();
      if (geometry) {
        const packing=packingMesh(geometry,latest.current.placements,latest.current.hidden); mesh=packing.mesh; ids=packing.ids;
        (mesh.material as THREE.MeshStandardMaterial).clippingPlanes=[plane]; scene.add(mesh);
      }
      if (envelopeGeometry) {
        const packing=packingMesh(envelopeGeometry,latest.current.placements,latest.current.hidden); envelopeMesh=packing.mesh; ids=packing.ids;
        (envelopeMesh.material as THREE.MeshStandardMaterial).clippingPlanes=[plane]; scene.add(envelopeMesh);
      }
      appearance();
    };
    const resize = () => {
      const width = Math.max(element.clientWidth, 1), height = Math.max(element.clientHeight, 1);
      renderer.setSize(width, height);
      if (camera instanceof THREE.PerspectiveCamera) camera.aspect = width / height;
      else { camera.left = -size * width / height; camera.right = size * width / height; camera.top = size; camera.bottom = -size; }
      camera.updateProjectionMatrix(); invalidate();
    };
    const updateDimensions = () => {
      [w, d, h] = latest.current.dimensions; size = Math.max(w, d, h, 1);
      box.scale.set(w, d, h); box.position.set(w / 2, d / 2, h / 2);
      edges.scale.copy(box.scale); edges.position.copy(box.position);
      grid.scale.setScalar(size * 2); grid.position.set(w / 2, d / 2, -.02); axes.scale.setScalar(size * .2);
      light.position.set(size, -size, size * 3);
      controls.maxDistance = size * 20; controls.minDistance = size * .01; camera.far = size * 100;
      // A view framed for the previous box shows a new one cropped or tiny, so frame it again.
      appearance(); resize(); fit();
    };
    updates.current = {
      instances, dimensions: updateDimensions, appearance,
      projection: () => {
        if (latest.current.orthographic === (camera instanceof THREE.OrthographicCamera)) return;
        const next = latest.current.orthographic ? new THREE.OrthographicCamera(-size, size, size, -size, .01, size * 100) : new THREE.PerspectiveCamera(42, 1, .01, size * 100);
        next.position.copy(camera.position); next.quaternion.copy(camera.quaternion); next.up.copy(camera.up);
        camera = next; controls.object = next; controls.update(); resize();
      },
      envelope: descriptor => {
        let cancelled=false;
        clearMesh(); envelopeGeometry?.dispose(); envelopeGeometry=null; instances();
        setEnvelopeLoading(!!descriptor); waiting.envelope = !!descriptor;
        if (descriptor) bridge.preview({preview_id:descriptor.preview_id}).then(bytes=>{
          if (disposed || cancelled) return;
          const data=bytes instanceof ArrayBuffer?bytes:new Uint8Array(bytes).buffer;
          if (data.byteLength!==descriptor.byte_length) throw new Error('Envelope preview length mismatch.');
          const parsed=new PLYLoader().parse(data);
          if (!parsed.index || parsed.index.count/3!==descriptor.triangle_count) {parsed.dispose();throw new Error('Envelope preview metadata mismatch.');}
          parsed.computeVertexNormals(); envelopeGeometry=parsed; instances(); waiting.envelope = false;
        }).catch(e=>{if(!disposed&&!cancelled)setError(`Envelope preview unavailable: ${String(e)}`);})
          .finally(()=>{if(!disposed&&!cancelled)setEnvelopeLoading(false);});
        return ()=>{cancelled=true;};
      },
      preview: descriptor => {
        let cancelled = false;
        clearMesh(); geometry?.dispose(); geometry = null; instances();
        if (!failed) setError(null); setLoading(!!descriptor); waiting.preview = !!descriptor;
        if (descriptor) bridge.preview({ preview_id: descriptor.preview_id }).then(bytes => {
          if (disposed || cancelled) return;
          const data = bytes instanceof ArrayBuffer ? bytes : new Uint8Array(bytes).buffer;
          if (data.byteLength !== descriptor.byte_length) throw new Error('Preview length differs from its registered descriptor.');
          const parsed = new PLYLoader().parse(data);
          try {
            if (!parsed.index || parsed.index.count / 3 !== descriptor.triangle_count) throw new Error('Preview triangle/index metadata differs from its registered descriptor.');
            parsed.computeVertexNormals(); geometry = parsed; instances(); waiting.preview = false;
          } catch (e) { clearMesh(); geometry = null; parsed.dispose(); throw e; }
        }).catch(e => { if (!disposed && !cancelled) setError(`Preview unavailable: ${String(e)}. Native export remains available.`); }).finally(() => { if (!disposed && !cancelled) setLoading(false); });
        return () => { cancelled = true; };
      },
    };
    const observer = new ResizeObserver(resize); observer.observe(element);
    updateDimensions(); fitAction.current = fit; fit();
    if (snapshot) snapshot.current = () => {
      // Nothing to export while a mesh is loading or failed to load, or without copies.
      if (disposed || failed || waiting.preview || waiting.envelope || (!mesh && !envelopeMesh)) return null;
      // A shown WebGL frame clears its drawing buffer, so render one now and read it
      // in the same task, on the viewer's dark background instead of transparency.
      const background = scene.background;
      scene.background = new THREE.Color('#101c27');
      try {
        renderer.render(scene, camera);
        const url = renderer.domElement.toDataURL('image/png');
        return Uint8Array.from(atob(url.slice(url.indexOf(',') + 1)), c => c.charCodeAt(0));
      } finally { scene.background = background; invalidate(); }
    };
    let down: [number, number] | null = null;
    const pointerDown = (event: PointerEvent) => { down = [event.clientX, event.clientY]; };
    const pointerUp = (event: PointerEvent) => {
      if (!down || Math.hypot(event.clientX - down[0], event.clientY - down[1]) > 5 || (!mesh && !envelopeMesh)) return;
      const rect = renderer.domElement.getBoundingClientRect();
      raycaster.setFromCamera(new THREE.Vector2((event.clientX - rect.left) / rect.width * 2 - 1, -(event.clientY - rect.top) / rect.height * 2 + 1), camera);
      const pickMesh=latest.current.geometryView==='envelope' ? envelopeMesh ?? mesh : mesh ?? envelopeMesh;
      if (!pickMesh) return;
      const hit = raycaster.intersectObject(pickMesh).find(hit => hit.instanceId !== undefined && hit.point.z <= h * latest.current.clip / 100);
      latest.current.onSelect(hit?.instanceId === undefined ? null : ids[hit.instanceId]);
    };
    renderer.domElement.addEventListener('pointerdown', pointerDown); renderer.domElement.addEventListener('pointerup', pointerUp);
    return () => {
      disposed = true; if (frame !== null) cancelAnimationFrame(frame);
      updates.current = null; fitAction.current = () => {}; if (snapshot) snapshot.current = () => null;
      observer.disconnect(); controls.removeEventListener('change', invalidate); controls.dispose();
      renderer.domElement.removeEventListener('pointerdown', pointerDown); renderer.domElement.removeEventListener('pointerup', pointerUp);
      clearMesh(); geometry?.dispose(); envelopeGeometry?.dispose();
      boxGeometry.dispose(); boxMaterial.dispose(); edgesGeometry.dispose(); edgesMaterial.dispose(); grid.geometry.dispose();
      const gridMaterials = Array.isArray(grid.material) ? grid.material : [grid.material]; gridMaterials.forEach(m => m.dispose());
      axes.geometry.dispose(); (Array.isArray(axes.material) ? axes.material : [axes.material]).forEach(m => m.dispose());
      renderer.dispose(); renderer.domElement.remove();
    };
  }, []);
  useEffect(() => updates.current?.preview(preview), [preview?.preview_id, preview?.sha256, preview?.byte_length, preview?.triangle_count]);
  useEffect(() => updates.current?.envelope(envelopePreview ?? null), [envelopePreview?.preview_id, envelopePreview?.sha256, envelopePreview?.byte_length, envelopePreview?.triangle_count]);
  useEffect(() => updates.current?.instances(), [placements, hidden]);
  useEffect(() => updates.current?.dimensions(), [dimensions[0], dimensions[1], dimensions[2]]);
  useEffect(() => updates.current?.appearance(), [clip, opacity, selected, geometryView]);
  useEffect(() => updates.current?.projection(), [orthographic]);

  return <section className="viewer" aria-label="Packing viewer">
    <div className="viewer-heading"><div><span className="eyebrow">WORKSPACE</span><h2>{mode === 'result' ? 'Validated packing' : preview ? 'Object preview' : 'Packing viewer'}</h2></div><span className="frame-tag">mm · Z up</span></div>
    <div className="viewport" ref={host} aria-label="3D packing canvas" />
    {!preview && !error && <div className="empty-view"><span className="empty-symbol">◇</span><h3>Import an STL to begin</h3><p>The box shows the usable interior volume.<br />Completed results retain their original settings.</p></div>}
    {(loading || envelopeLoading || error) && <div className="viewer-notice" role={error ? 'alert' : 'status'}>{error ?? 'Loading shared display mesh…'}</div>}
    <div className="dimension-label">{dimensions.map(v => Number.isFinite(v) ? v : '—').join(' × ')} mm <span>internal volume</span></div>
    <div className="viewer-toolbar"><label>Geometry <select aria-label="Geometry display" value={envelopePreview ? geometryView : 'original'} disabled={!envelopePreview} onChange={e=>setGeometryView(e.target.value as typeof geometryView)}><option value="original">Original</option><option value="envelope">Packing envelope</option><option value="overlay">Overlay</option></select></label><button onClick={() => fitAction.current()} title="Fit to container">↗ Fit view</button><button onClick={() => setOrthographic(v => !v)}>{orthographic ? 'Orthographic' : 'Perspective'}</button><label>Box <input aria-label="Container transparency" type="range" min="0" max="40" value={opacity} onChange={e => setOpacity(Number(e.target.value))} /></label><label>Clip Z <input aria-label="Clipping height" type="range" min="0" max="100" value={clip} onChange={e => setClip(Number(e.target.value))} /></label></div>
    <div className="viewer-help">Drag to orbit · Right-drag to pan · Scroll to zoom <span><b className="axis-x">X</b> <b className="axis-y">Y</b> <b className="axis-z">Z</b></span></div>
  </section>;
}

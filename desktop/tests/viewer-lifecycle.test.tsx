import { act, cleanup, fireEvent, render, screen } from '@testing-library/react';
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest';
import type { Camera, Scene } from 'three';
import { Box3, Color, InstancedMesh, Matrix4, Mesh, MeshBasicMaterial } from 'three';
import type { OrbitControls } from 'three/addons/controls/OrbitControls.js';
import type { Desktop, Results } from '../src/generated/contracts';
import fixtures from '../../tests/contracts/schema-fixtures.json';
import nativePreview from './fixtures/cube10mm-double.json';

const device = vi.hoisted(() => ({ created: vi.fn(), disposed: vi.fn(), render: vi.fn(), loop: null as (() => void) | null, controls: [] as OrbitControls[] }));
const native = vi.hoisted(() => ({ state: vi.fn(), preview: vi.fn(), onDrop: vi.fn(() => Promise.resolve(() => {})) }));
vi.mock('../src/bridge', () => ({ nativeAvailable: () => true, bridge: native }));
vi.mock('three', async importOriginal => {
  const actual = await importOriginal<typeof import('three')>();
  return { ...actual, WebGLRenderer: class {
    domElement = document.createElement('canvas');
    constructor() { device.created(); }
    setPixelRatio() {}
    setSize() {}
    setAnimationLoop(callback: (() => void) | null) { device.loop = callback; }
    render = device.render;
    dispose = device.disposed;
  } };
});
vi.mock('three/addons/controls/OrbitControls.js', async importOriginal => {
  const actual = await importOriginal<typeof import('three/addons/controls/OrbitControls.js')>();
  return { OrbitControls: class extends actual.OrbitControls {
    constructor(...args: ConstructorParameters<typeof actual.OrbitControls>) { super(...args); device.controls.push(this); }
  } };
});
import { App } from '../src/App';
import { Viewer } from '../src/Viewer';

const bytes = Uint8Array.from(atob(nativePreview.ply_base64), c => c.charCodeAt(0)).buffer;
const preview: NonNullable<Desktop.ImportedObject['preview']> = { preview_id: 'cube', format: 'ply', sha256: nativePreview.sha256, byte_length: bytes.byteLength, triangle_count: 12, coordinate_frame: 'object_local_mm' };
const pose: Results.Placement = { copy_id: 'cube-1', translation_mm: [5,5,5], quaternion_xyzw: [0,0,0,1], local_to_world: [[1,0,0,5],[0,1,0,5],[0,0,1,5],[0,0,0,1]] };
let frames: Map<number, FrameRequestCallback>;
let nextFrame: number;
async function settle() { await act(async () => { await Promise.resolve(); }); }
function frame() {
  const callbacks = [...frames.values()]; frames.clear();
  act(() => { callbacks.forEach(callback => callback(0)); device.loop?.(); });
}
function drain() {
  for (let i = 0; i < 500 && (frames.size || device.loop); i++) frame();
}
function visibleMesh() {
  const scene = device.render.mock.lastCall![0] as Scene;
  return scene.children.find(child => child instanceof InstancedMesh) as InstancedMesh | undefined;
}
beforeEach(() => {
  vi.useFakeTimers(); frames = new Map(); nextFrame = 0; device.controls = []; device.loop = null;
  vi.stubGlobal('ResizeObserver', class { observe() {} disconnect() {} });
  vi.stubGlobal('requestAnimationFrame', (callback: FrameRequestCallback) => { frames.set(++nextFrame, callback); return nextFrame; });
  vi.stubGlobal('cancelAnimationFrame', (id: number) => frames.delete(id));
  native.preview.mockResolvedValue(bytes);
});
afterEach(() => { cleanup(); vi.useRealTimers(); vi.unstubAllGlobals(); vi.clearAllMocks(); });

describe('UI-02/UI-03 / AT-15 persistent viewer (device adapter, real PLY and controls)', () => {
  it.each(['object', 'result'] as const)('keeps a deferred %s preview installed across cloned progress revisions', async mode => {
    const fixture = fixtures.find(f => f.kind === 'results' && f.schema_valid && f.semantic_valid)!;
    const document = structuredClone(fixture.value) as unknown as Desktop.ResultSnapshot['document'];
    document.container = { kind: 'box', dimensions_mm: [40,40,40] }; document.placements = [pose]; document.count = 1;
    const initial: Desktop.State = { desktop_version: 1, session_id: 'viewer-progress', revision: 1, object: { id: 'object', display_name: 'Cube.stl', report: document.assets.object, preview }, draft_settings: { desktop_version: 1, box_dimensions_mm: [40,40,40], clearance_mm: { pair: 0, wall: 0 }, orientation: { mode: 'fixed', quaternion_xyzw: [0,0,0,1] }, pitch_mm: 2, budget_seconds: 60, seed: '0' }, result: mode === 'result' ? { id: 'result', document, preview, origin: 'solve' } : null, operation: null, last_error: null };
    native.state.mockResolvedValue(initial);
    let resolve!: (value: ArrayBuffer) => void;
    native.preview.mockImplementation(() => new Promise<ArrayBuffer>(done => { resolve = done; }));
    render(<App />); await settle();
    expect(native.preview).toHaveBeenCalled();
    for (let revision = 2; revision <= 5; revision++) {
      const progress = structuredClone(initial); progress.revision = revision;
      progress.operation = { id: 'solve', kind: 'solve', phase: 'placing', started_at: '2026-10-10T00:00:00Z', finished_at: null, result_id: null, detail: `Progress ${revision}` };
      native.state.mockResolvedValue(progress);
      await act(async () => { await vi.advanceTimersByTimeAsync(250); });
    }
    expect(native.preview).toHaveBeenCalledOnce(); expect(device.created).toHaveBeenCalledOnce();
    await act(async () => { resolve(bytes); }); drain();
    expect(screen.queryByText('Loading shared display mesh…')).toBeNull();
    expect(visibleMesh()?.count).toBe(1);
    const installed = visibleMesh(); const camera = device.render.mock.lastCall![1] as Camera;
    const position = camera.position.clone();
    native.state.mockResolvedValue({ ...structuredClone(initial), revision: 6 });
    await act(async () => { await vi.advanceTimersByTimeAsync(250); }); drain();
    expect(visibleMesh()).toBe(installed); expect(camera.position.equals(position)).toBe(true);
    expect(screen.queryByText('Loading shared display mesh…')).toBeNull();
    expect(native.preview).toHaveBeenCalledOnce(); expect(device.disposed).not.toHaveBeenCalled();
  });

  it('T015 preserves camera, shared mesh, selection and instance identity across live polling and terminal metadata', async()=>{
    const fixture=fixtures.find(f=>f.kind==='results'&&f.schema_valid&&f.semantic_valid)!;
    const document=structuredClone(fixture.value) as unknown as Desktop.ResultSnapshot['document'];
    document.container={kind:'box',dimensions_mm:[40,40,40]};
    const live:Desktop.LiveResult={publication_version:1,session_id:'live-viewer',native_epoch:'native',operation_id:'solve',
      settings_id:'settings',solution_revision:1,sequence:1,count:24,validation_status:'valid',
      settings:{desktop_version:1,box_dimensions_mm:[40,40,40],clearance_mm:{pair:0,wall:0},
        orientation:{mode:'fixed',quaternion_xyzw:[0,0,0,1]},pitch_mm:2,budget_seconds:60,seed:'0'},preview,
      placements:Array.from({length:24},(_,i)=>({...pose,copy_id:`copy-${i}`})) as Desktop.LiveResult['placements']};
    const initial:Desktop.State={desktop_version:1,session_id:'live-viewer',revision:1,
      object:{id:'object',display_name:'Cube.stl',report:document.assets.object,preview},draft_settings:live.settings,
      result:null,live_result:live,last_error:null,operation:{id:'solve',kind:'solve',phase:'placing',
        started_at:'2026-10-11T00:00:00Z',finished_at:null,result_id:null,detail:null}};
    native.state.mockResolvedValue(initial);native.preview.mockResolvedValue(bytes);
    render(<App/>);await settle();drain();
    const mesh=visibleMesh()!;const geometry=mesh.geometry;
    const camera=device.render.mock.lastCall![1] as Camera;const position=camera.position.clone();
    fireEvent.change(screen.getByLabelText('Select copy'),{target:{value:'copy-0'}});
    fireEvent.change(screen.getByLabelText('Clipping height'),{target:{value:'50'}});drain();
    const equal=structuredClone(initial);equal.revision=2;equal.live_result!.sequence=2;
    equal.live_result!.solution_revision=2;equal.live_result!.placements[0].translation_mm=[99,99,99];
    native.state.mockResolvedValue(equal);await act(async()=>{await vi.advanceTimersByTimeAsync(250);});drain();
    const compacted=visibleMesh()!;expect(compacted).not.toBe(mesh);expect(compacted.geometry).toBe(geometry);
    const changedPose=new Matrix4();compacted.getMatrixAt(0,changedPose);
    expect(changedPose.elements.slice(12,15)).toEqual([99,99,99]);
    expect((screen.getByLabelText('Select copy') as HTMLSelectElement).value).toBe('copy-0');
    const higher=structuredClone(initial);higher.revision=3;higher.live_result!.solution_revision=3;
    higher.live_result!.sequence=3;higher.live_result!.count=25;
    higher.live_result!.placements.push({...pose,copy_id:'copy-24'});
    native.state.mockResolvedValue(higher);await act(async()=>{await vi.advanceTimersByTimeAsync(250);});drain();
    const installed=visibleMesh()!;expect(installed.count).toBe(25);expect(installed.geometry).toBe(geometry);
    expect(camera.position.distanceTo(position)).toBeLessThan(1e-9);
    const terminal=structuredClone(higher);terminal.revision=4;terminal.operation!.finished_at='2026-10-11T00:00:02Z';
    document.count=25;document.placements=higher.live_result!.placements;document.solution_revision=3;
    terminal.result={id:'terminal-files',document,preview,origin:'solve'};
    native.state.mockResolvedValue(terminal);await act(async()=>{await vi.advanceTimersByTimeAsync(250);});drain();
    expect(visibleMesh()).toBe(installed);expect(native.preview).toHaveBeenCalledOnce();
    expect(device.created).toHaveBeenCalledOnce();expect(camera.position.distanceTo(position)).toBeLessThan(1e-9);
    expect((screen.getByLabelText('Clipping height') as HTMLInputElement).value).toBe('50');
    expect((screen.getByLabelText('Select copy') as HTMLSelectElement).value).toBe('copy-0');
    const settled=device.render.mock.calls.length;await act(async()=>{await vi.advanceTimersByTimeAsync(1000);});drain();
    expect(device.render).toHaveBeenCalledTimes(settled);expect(device.loop).toBeNull();
  });

  it('updates poses, visibility, selection, clipping, dimensions and projection without refetching geometry', async () => {
    const props = { mode: 'result' as const, preview, placements: [pose], dimensions: [40,40,40] as [number,number,number], hidden: new Set<string>(), selected: null as string | null, onSelect: vi.fn() };
    const view = render(<Viewer {...props} />); await settle(); drain();
    const geometry = visibleMesh()!.geometry;
    const source = JSON.stringify(props.placements);
    const camera = device.render.mock.lastCall![1] as Camera; const position = camera.position.clone();
    const moved = { ...pose, translation_mm: [15,5,5] as [number,number,number] };
    view.rerender(<Viewer {...props} placements={[moved]} selected="cube-1" onSelect={vi.fn()} />); drain();
    expect(camera.position.distanceTo(position)).toBeLessThan(1e-9);
    view.rerender(<Viewer {...props} placements={[moved]} selected="cube-1" dimensions={[50,40,40]} onSelect={vi.fn()} />); drain();
    const matrix = new Matrix4(); visibleMesh()!.getMatrixAt(0, matrix);
    expect(matrix.elements[12]).toBe(15); expect(visibleMesh()!.geometry).toBe(geometry);
    const color = new Color(); visibleMesh()!.getColorAt(0, color);
    expect(color.getHexString()).toBe('ffbb6b');
    const scene = device.render.mock.lastCall![0] as Scene;
    const box = scene.children.find(child => child instanceof Mesh && child.material instanceof MeshBasicMaterial) as Mesh;
    expect(new Box3().setFromObject(box).max.toArray()).toEqual([50,40,40]);
    // A new box is framed again: the camera looks at its centre from the fitted distance.
    expect(camera.position.distanceTo(position.clone().set(25 + 50 * 1.7, 20 - 50 * 2.1, 20 + 50 * 1.5))).toBeLessThan(1e-6);
    fireEvent.change(screen.getByLabelText('Clipping height'), { target: { value: '50' } });
    fireEvent.change(screen.getByLabelText('Container transparency'), { target: { value: '25' } }); drain();
    const material = visibleMesh()!.material as import('three').MeshStandardMaterial;
    expect(material.clippingPlanes![0].constant).toBe(20);
    expect((box.material as MeshBasicMaterial).opacity).toBe(.25);
    view.rerender(<Viewer {...props} hidden={new Set(['cube-1'])} />); drain();
    expect(visibleMesh()!.count).toBe(0);
    fireEvent.click(screen.getByRole('button', { name: 'Perspective' })); drain();
    expect((device.render.mock.lastCall![1] as import('three').OrthographicCamera).isOrthographicCamera).toBe(true);
    expect(native.preview).toHaveBeenCalledOnce(); expect(device.created).toHaveBeenCalledOnce();
    expect(JSON.stringify(props.placements)).toBe(source);
    view.unmount(); expect(device.disposed).toHaveBeenCalledOnce(); expect(frames.size).toBe(0);
  });

  it('loads a changed preview once and ignores an obsolete response', async () => {
    const pending = new Map<string, (data: ArrayBuffer) => void>();
    native.preview.mockImplementation(({ preview_id }: { preview_id: string }) => new Promise<ArrayBuffer>(resolve => pending.set(preview_id, resolve)));
    const props = { mode: 'result' as const, preview, placements: [pose], dimensions: [40,40,40] as [number,number,number], hidden: new Set<string>(), selected: null, onSelect: vi.fn() };
    const view = render(<Viewer {...props} />);
    view.rerender(<Viewer {...props} preview={{ ...preview, preview_id: 'new-cube' }} />);
    await act(async () => { pending.get('new-cube')!(bytes); }); drain();
    const installed = visibleMesh(); expect(installed?.count).toBe(1);
    await act(async () => { pending.get('cube')!(new ArrayBuffer(0)); }); drain();
    expect(visibleMesh()).toBe(installed); expect(screen.queryByRole('alert')).toBeNull();
    expect(native.preview).toHaveBeenCalledTimes(2);
    view.rerender(<Viewer {...props} preview={{ ...preview, preview_id: 'unmounted-cube' }} />);
    view.unmount();
    const renders = device.render.mock.calls.length;
    await act(async () => { pending.get('unmounted-cube')!(bytes); }); drain();
    expect(device.render).toHaveBeenCalledTimes(renders); expect(frames.size).toBe(0);
  });

  it('renders changes and real orbit damping until settled, then stops scheduling idle frames', async () => {
    render(<Viewer mode="result" preview={preview} placements={[pose]} dimensions={[40,40,40]} hidden={new Set()} selected={null} onSelect={() => {}} />);
    await settle(); drain();
    const idle = device.render.mock.calls.length; frame(); frame();
    expect(device.render).toHaveBeenCalledTimes(idle);
    const controls = device.controls[0]; const before = controls.getAzimuthalAngle();
    act(() => controls.rotateLeft(.5)); frame();
    const first = controls.getAzimuthalAngle(); frame();
    expect(controls.getAzimuthalAngle()).not.toBe(first); expect(first).not.toBe(before);
    drain(); expect(frames.size).toBe(0); expect(device.loop).toBeNull();
    const settled = device.render.mock.calls.length; frame(); frame();
    expect(device.render).toHaveBeenCalledTimes(settled); expect(settled).toBeGreaterThan(idle + 2);
  });
});

it('exports the current view from a frame rendered for it, on an opaque background', async () => {
  const snapshot = { current: (): Uint8Array | null => null };
  const view = render(<Viewer mode="result" preview={preview} placements={[pose]} dimensions={[40,40,40]} hidden={new Set()} selected={null} onSelect={() => {}} snapshot={snapshot} />);
  await settle(); drain();
  // A shown WebGL frame clears its drawing buffer: the canvas reads back blank
  // unless a frame is rendered in the same task as the read.
  let drawn = false, background: unknown = null;
  device.render.mockImplementationOnce((scene: Scene) => { drawn = true; background = scene.background; });
  const canvas = document.querySelector('canvas')!;
  canvas.toDataURL = () => `data:image/png;base64,${drawn ? btoa('\x89PNG\r\n\x1a\nframe') : ''}`;
  const png = snapshot.current()!;
  expect(String.fromCharCode(...png)).toBe('\x89PNG\r\n\x1a\nframe');
  expect((background as Color).getHexString()).toBe('101c27');
  expect((device.render.mock.lastCall![0] as Scene).background).toBeNull();
  view.unmount();
  expect(snapshot.current()).toBeNull();
});

it('has no view to export until the displayed meshes have loaded', async () => {
  // The original preview arrives at once; the packing envelope is still on its way.
  let envelope!: (data: ArrayBuffer) => void;
  native.preview.mockImplementation(({ preview_id }: { preview_id: string }) =>
    preview_id === 'envelope' ? new Promise<ArrayBuffer>(resolve => { envelope = resolve; }) : Promise.resolve(bytes));
  const snapshot = { current: (): Uint8Array | null => null };
  const props = { mode: 'result' as const, placements: [pose], dimensions: [20,20,20] as [number,number,number], hidden: new Set<string>(), selected: null, onSelect: () => {}, snapshot };
  const view = render(<Viewer {...props} preview={null} />); await settle(); drain();
  document.querySelector('canvas')!.toDataURL = () => `data:image/png;base64,${btoa('\x89PNG\r\n\x1a\nframe')}`;
  // An empty box is not the packing.
  expect(snapshot.current()).toBeNull();
  view.rerender(<Viewer {...props} preview={preview} envelopePreview={{ ...preview, preview_id: 'envelope' }} />); await settle(); drain();
  expect(snapshot.current()).toBeNull();
  await act(async () => { envelope(bytes); }); drain();
  expect(snapshot.current()).not.toBeNull();
});

it('switches original, envelope and overlay with identical packed-copy transforms', async () => {
  render(<Viewer mode="result" preview={preview} envelopePreview={{...preview,preview_id:'envelope'}} placements={[pose]} dimensions={[20,20,20]} hidden={new Set()} selected={null} onSelect={()=>{}}/>);
  await settle(); frame();
  const scene=device.render.mock.lastCall![0] as Scene;
  const meshes=scene.children.filter(child=>child instanceof InstancedMesh) as InstancedMesh[];
  expect(meshes).toHaveLength(2);
  expect(meshes.every(mesh=>mesh.visible)).toBe(true);
  const a=new Matrix4(),b=new Matrix4();meshes[0].getMatrixAt(0,a);meshes[1].getMatrixAt(0,b);
  expect(a.elements).toEqual(b.elements);
  fireEvent.change(screen.getByLabelText('Geometry display'),{target:{value:'envelope'}});frame();
  expect(meshes[0].visible).toBe(false);expect(meshes[1].visible).toBe(true);
  fireEvent.change(screen.getByLabelText('Geometry display'),{target:{value:'original'}});frame();
  expect(meshes[0].visible).toBe(true);expect(meshes[1].visible).toBe(false);
});

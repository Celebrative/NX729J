"""Resolve GN5 property diagnostics against extracted 24A446 CFStrings."""
import re
import struct
import subprocess
import sys
from collections import defaultdict
from pathlib import Path

images = Path(__file__).resolve().parents[3]/'research/camera-isp/ios-extract'
points = ('installed','posted-start','posted-stop','stream-start','source-start',
          'source-attachments','emit','drop','stabilization','image-queue','remote-queue',
          'first-remote-video','still-sink','preview-history','stitcher')


def properties(image):
    data = image.read_bytes()
    segments = []
    pos = 32
    for _ in range(struct.unpack_from('<I', data, 16)[0]):
        cmd, size = struct.unpack_from('<II', data, pos)
        if cmd == 25:
            segments.append(struct.unpack_from('<4Q', data, pos+24))
        pos += size

    def offset(address, length):
        for base, _, start, size in segments:
            if base <= address and address+length <= base+size:
                return start+address-base
        raise ValueError

    for line in subprocess.check_output(['nm', '-gU', image], text=True).splitlines():
        if not re.search(r'_kFigCapture(?:Stream|Device)?Property_', line):
            continue
        address, _, symbol = line.split()
        try:
            obj, = struct.unpack_from('<Q', data, offset(int(address, 16), 8))
            _, flags, ptr, length = struct.unpack_from('<4Q', data, offset(obj, 32))
            if flags != 1992 or not 0 < length < 512:
                continue
            start = offset(ptr, length)
        except ValueError:
            continue  # Some constants point outside the extracted Mach-O.
        h = 2166136261
        for byte in data[start:start+length]:
            h = ((h ^ byte)*16777619) & 0xffffffff
        yield h & 0x3fffffff, symbol[1:]


if __name__ == '__main__':
    nodes = defaultdict(set)
    symbols = subprocess.check_output(['nm','-an',images/'CMCapture'],text=True)
    for name in set(re.findall(r'\[([A-Za-z0-9_]+) ',symbols)):
        code = 2166136261
        for byte in name.encode():
            code = ((code ^ byte)*16777619) & 0xffffff
        nodes[code].add(name)
    index = defaultdict(set)
    for framework in ('CMCaptureDevice', 'CMCaptureCore', 'CMCapture'):
        for h, symbol in properties(images/framework):
            index[h].add(symbol)
    print(len(index), 'distinct property hashes')
    for path in sys.argv[1:]:
        seen = set()
        for line in Path(path).read_text(errors='replace').splitlines():
            if '[gn5]' not in line:
                continue
            message = line.split('[gn5] ', 1)[-1]
            event = re.fullmatch(r'(provider|replay|graph-snapshot) ((?:#\d+ )?stream=\d+ ns=\d+) ([\w-]+) value=(-?\d+)', message)
            if event:
                source, identity, stage, raw = event.groups()
                key = (identity.split('stream=')[-1],stage,raw) if stage.startswith('graph') else identity
                if key in seen:
                    continue
                seen.add(key)
                value = int(raw)
                detail = raw
                if stage == 'graph':
                    point, count = divmod(value & 0xffffffff, 1<<24)
                    if point == 61:
                        bs = [(count >> (8*i)) & 0xff for i in range(3)]
                        detail = 'still option key chunk: ' + repr(bytes(x for x in bs if x).decode('utf-8','replace')) + f' ({count:#08x})'
                    elif point == 63:
                        flags = ('timer','photo-enabled','photo-output','pending')
                        detail = (f'trigger #{count & 0xff} ' +
                                  ','.join(k for i,k in enumerate(flags) if count & (1<<(8+i))) + ' none' if not (count & 0xf00) else
                                  f'trigger #{count & 0xff} ' +
                                  ','.join(k for i,k in enumerate(flags) if count & (1<<(8+i))))
                    elif point == 64:
                        detail = f'accept={count & 0xffff} reject={(count>>16)&0x7f} pending={(count>>23)&1}'
                    elif point in (65,66):
                        w = ((count >> 4) & 0x3ff) << 2
                        h = ((count >> 14) & 0x3ff) << 2
                        label = 'photo delivered' if point == 65 else 'still returned'
                        detail = f'{label} #{count & 0xf} {w}x{h}'
                    elif point == 152:
                        w = ((count >> 12) & 0xfff) << 1
                        h = (count & 0xfff) << 1
                        detail = f'raw config {w}x{h}'
                    elif point == 153:
                        w = ((count >> 2) & 0x7ff) << 2
                        h = ((count >> 11) & 0x7ff) << 2
                        detail = f'raw delivered #{count >> 22} {w}x{h}'
                    elif point == 154:
                        detail = f'raw delivery failed count={count}'
                    elif point in (205,206,207,208,209,210):
                        # Lossless full-width dimensions. Old points 65-68 used
                        # 10-bit quarter-resolution fields that truncated high
                        # resolutions; keep those historical decoders unchanged.
                        name = ('photo-delivered width','photo-delivered height',
                                'still-config width','still-config height',
                                'primary-config width','primary-config height')[point-205]
                        detail = f'{name}={count}'
                    elif point in (67,68):
                        if count & 0x800000:
                            detail = f'config failure code={count & 0xff:#x}'
                        else:
                            w = (count & 0x3ff) << 2
                            h = ((count >> 10) & 0x3ff) << 2
                            fmt = (count >> 20) & 0xf
                            label = 'still config' if point == 67 else 'primary config'
                            detail = f'{label} {w}x{h} fmt-code={fmt}'
                    elif point == 69:
                        detail = (f'handlers out={count&1} still={(count>>1)&1} raw={(count>>7)&1} '
                                  f'merged-keys={(count>>2)&0x1f} input-keys={(count>>8)&0x1f}')
                    elif point == 70:
                        detail = (f'enabled primary={count&1} still={(count>>1)&1} raw={(count>>7)&1} '
                                  f'keys={(count>>2)&0x1f}')
                    elif point == 71:
                        flags = ('timer','photo-enabled','photo-output','pending')
                        kinds = {0:'?',1:'nil',2:'null',3:'number',4:'string',5:'dictionary',6:'array',7:'other'}
                        detail = (f'trigger #{count & 0xff}: ' +
                                  (','.join(k for i,k in enumerate(flags) if count & (1<<(8+i))) or 'none') +
                                  f' options-dict={(count>>12)&1} option-keys={(count>>13)&0x3f} '
                                  f'value-kind={kinds.get((count>>19)&7, str((count>>19)&7))}')
                    elif point == 72:
                        if count & 0x100000:
                            detail = (f'option key idx={(count>>12)&0xff} '
                                      f'kind={(count>>8)&0xf} trigger={count&0xff}')
                        else:
                            detail = f'option record trigger={count&0xff} keys={(count>>8)&0xff}'
                    elif point == 94:
                        kind = (count >> 22) & 3
                        low = count & 0x3fffff
                        detail = ('option value ' +
                                  ('number=' + str(low) if kind == 0 else
                                   ('dict-count=' if kind == 1 else 'array-count=') + str(low) if kind in (1,2) else
                                   'string-length=' + str(low)))
                    elif point == 118:
                        detail = f'current-still-settings calls={count & 0xffff} nonnil={(count>>16)&1}'
                    elif 95 <= point <= 117:
                        names = ('still-coordinator-capture','still-coordinator-prepare',
                                 'still-coordinator-initiate','session-did-capture-photo',
                                 'device-service-pending','device-handle-pending',
                                 'device-will-emit-still','stream-reset-still-state',
                                 'coordinator-attempt-complete','device-capture-now',
                                 'device-capture-on-stream','coordinator-begin-moment',
                                 'stream-prepare-firmware-still','sink-set-handler',
                                 'sink-node-error','photo-encoder-render',
                                 'coordinator-render','filter-render','scaler-render',
                                 'buffer-router-render','frame-coordinator-render',
                                 'session-will-begin-capture','encoder-node-error')
                        if point in (110,111):
                            mask=(count>>16)&0xff
                            keys=('sample','still-settings','still-image-settings',
                                  'capture-settings','capture-type','processing-flags')
                            present=','.join(k for i,k in enumerate(keys) if mask & (1<<i)) or 'none'
                            detail=f'{names[point-95]} count={count & 0xffff} attach={present}'
                        else:
                            detail = f'{names[point-95]} count={count}'
                    elif point == 124:
                        err = count & 0xffffff
                        if err & 0x800000: err -= 0x1000000
                        detail = f'sink-error-code err={err}'
                    elif point in (119,120):
                        label = 'filetype-low16' if point == 119 else 'filetype-high16'
                        detail = f'{label}=0x{count & 0xffff:04x}'
                    elif point == 121:
                        call = (count >> 20) & 0xf
                        rc = count & 0xfffff
                        if rc & 0x80000: rc -= 0x100000
                        calls = {1:'open-container',2:'add-main',3:'add-thumbnail',
                                 4:'add-metadata',5:'add-aux-image',6:'close-and-copy',
                                 7:'close-container'}
                        detail = f'cmphoto {calls.get(call, f"call-{call}")} rc={rc}'
                    elif point == 122:
                        bits = ('filetype-getter','filetype-setter','codec-getter','codec-setter')
                        detail = 'photo-codec-hooks: ' + (','.join(b for i,b in enumerate(bits) if count & (1<<i)) or 'none')
                    elif point == 123:
                        bits = ('manager-open','manager-add-main','manager-add-thumbnail',
                                'manager-add-metadata','manager-add-aux','manager-close-copy',
                                'manager-close')
                        detail = 'photo-encoder-hooks: ' + (','.join(b for i,b in enumerate(bits) if count & (1<<i)) or 'none')
                    elif point in (125,126):
                        base = 0 if point == 125 else 3
                        bs = [(count >> (16-8*i)) & 0xff for i in range(3)]
                        text = ''.join(chr(x) if 32 <= x < 127 else '\0' for x in bs).rstrip('\0')
                        detail = f'sink-error-source[{base}:{base+3}] {text!r} bytes={bs}'
                    elif point == 127:
                        detail = f'sink-error-source-len={count & 0xff} has-settings={(count>>8)&1}'
                    elif point == 200:
                        armed = ', '.join(str(95+i) for i in range(24) if count & (1<<i))
                        detail = 'hooks-armed[95-118]: ' + (armed or 'none')
                    elif point == 201:
                        armed = ', '.join(str(124+i) for i in range(4) if count & (1<<i))
                        detail = 'hooks-armed[124-127]: ' + (armed or 'none')
                    elif point == 0:
                        detail = 'installed: ' + ', '.join(p for i,p in enumerate(points) if count & (1<<i))
                    elif point < len(points):
                        detail = f'{points[point]} {count}'
                    elif point == 15:
                        flags = ('consumer','preview-exists','preview','video','discard','suspended','bypass','unavailable')
                        detail = 'route: ' + (', '.join(k for i,k in enumerate(flags) if count & (1<<i)) or 'none')
                    elif 16 <= point <= 18:
                        label = ('source','consumer','destination')[point-16]
                        detail = label + ': ' + (', '.join(sorted(nodes[count])) or (hex(count) if count else 'nil'))
                    elif point in (19,20):
                        label = 'handlers' if point == 19 else 'enabled'
                        detail = f'{label} keys={count>>8} secondary={count&1} metadata={(count>>1)&1} raw={(count>>2)&1}'
                    elif point in (21,22):
                        detail = f'enqueue {"success" if point==21 else "failure"} {count}'
                    elif point == 23:
                        flags = ('blackened','first-frame-callback','current-configuration-first-frame',
                                 'display-timeout','fences')
                        detail = 'sink: ' + (', '.join(k for i,k in enumerate(flags) if count & (1<<i)) or 'none')
                    elif point == 24:
                        detail = f'camera daemon hv_vmm_present={count}' if count<2 else 'camera daemon hv_vmm_present unavailable'
                    elif point == 25:
                        detail = (f'preview lookup: source={count&1} video-data={(count>>1)&1} '
                                  f'output={(count>>2)&1} has-map={(count>>3)&1} '
                                  f'has-source-entry={(count>>4)&1} sources={count>>8}')
                    elif point == 26:
                        detail = 'preview lookup hook installed'
                    elif point == 28 and count < 32 and count & 7:
                        # r108 sent class flags followed by a separate point 30 hash.
                        flags=('camera-source','fan-out','image-sink','connect','preview-output')
                        detail='assign: ' + ', '.join(k for i,k in enumerate(flags) if count & (1<<i))
                    elif point == 28:
                        src=(count>>16)&0xff; dst=(count>>8)&0xff; flags=count&0xff
                        graph_nodes=('nil','camera-source','fan-out','image-sink','remote-sink',
                                     'stitcher','assistive-overlay','mrc','metadata-detector',
                                     'pixel-transfer','funnel','still-coordinator','face-detection',
                                     'stabilization','video-compressor','still-sink','other')
                        src_name=graph_nodes[src] if src<len(graph_nodes) else hex(src)
                        dst_name=graph_nodes[dst] if dst<len(graph_nodes) else hex(dst)
                        fl=('connect','preview-output','video-output','suspended','bypass','discard')
                        detail=f'assign {src_name} -> {dst_name}: ' + ', '.join(k for i,k in enumerate(fl) if flags & (1<<i))
                    elif point == 29:
                        detail = 'connection hook installed'
                    elif point == 30:
                        detail = 'assigned destination: ' + (', '.join(sorted(nodes[count])) or (hex(count) if count else 'nil'))
                    elif point in (31,32,33,34):
                        names=('primary','secondary','still','metadata','raw','still-raw','sashimi','sushi',
                               'focus-pixel','intermediate-tap','hue-map')
                        label='handlers' if point in (31,33) else 'config'
                        if point <= 32:
                            names=names[:8]  # r109/r110 truncated the mask
                        unknown=bool(count & (1<<8 if point<=32 else 1<<15))
                        detail=(f'{label} keys={count>>16} unknown={unknown} '
                                + ','.join(k for i,k in enumerate(names) if count & (1<<i)))
                    elif point in (35,36):
                        label='requested' if point==35 else 'to-build'
                        kinds=('preview','still','movie','iris')
                        flags=(*kinds,*(k+'-enabled' for k in kinds),'moment-recording','iris-movie')
                        detail=f'{label} connections={count>>16} ' + ','.join(
                            k for i,k in enumerate(flags) if count & (1<<i))
                        if count & 0x4000: detail+=' unrecognized-entry'
                        if count & 0x8000: detail+=' unavailable'
                    elif point == 37:
                        detail=f'parsed sinks preview={count&255} still={(count>>8)&255} movie={count>>16}'
                    elif point == 38:
                        detail='session parser hook installed'
                    elif point == 39:
                        flags=('source','existing-sink','device-lookup','cached-device',
                               'recovered-device','queue-request','queue-created','init-nonnull',
                               'direct-lookup','direct-device','direct-queue','direct-unavailable',
                               'gpu-service','plugin-loaded','plugin-dlopen','plugin-loaded-after-dlopen',
                               'plugin-device','plugin-device-failed')
                        detail='preview init: ' + (', '.join(k for i,k in enumerate(flags)
                                                           if count & (1<<i)) or 'none')
                    elif point == 40:
                        detail=f'preview hooks installed metal={count&1} queue={(count>>1)&1}'
                    elif point in (41,44,45,46,52):
                        label={41:'image-sink input',44:'source-attach input',
                               45:'pixel-transfer input',46:'pixel-transfer output',
                               52:'emitted sample'}[point]
                        unavailable={0xfffffc:'not-sample-buffer',0xfffffb:'no-image-buffer',
                                     0xfffff9:'lock-failed',0xfffff8:'no-plane',
                                     0xfffff7:'unsupported-format'}
                        if count in unavailable:
                            detail=f'{label} tone={unavailable[count]}'
                        else:
                            detail=(f'{label} tone={count:06x} '
                                    f'luma-nibbles={count>>20:x},{(count>>16)&15:x},'
                                    f'{(count>>12)&15:x},{(count>>8)&15:x},'
                                    f'{(count>>4)&15:x},{count&15:x}')
                    elif point in (42,47,48,49):
                        label={42:'image-sink input format',47:'pixel-transfer input format',
                               48:'pixel-transfer output format',49:'source-attach format'}[point]
                        detail=f'{label} low24={count:#08x}'
                    elif point == 53:
                        names={0:'nil',1:'camera-source',2:'fan-out',3:'image-sink',
                               4:'remote-sink',5:'stitcher',6:'assistive-overlay',7:'mrc',
                               8:'metadata-detector',9:'pixel-transfer',10:'funnel',
                               11:'still-coordinator',12:'face-detection',13:'stabilization',
                               14:'video-compressor',15:'still-sink',16:'other'}
                        detail='emitted by ' + names.get(count,hex(count))
                    elif point == 54:
                        detail='pixel-transfer hook installed' if count==1 else 'pixel-transfer hook missing'
                    elif point == 55:
                        names=('transfer-session','rotation-session','zero-fill-buffers',
                               'passthrough-allowed','live-input-crop','first-frame-processed')
                        detail=('transfer live: ' + (', '.join(k for i,k in enumerate(names)
                                                               if count & (1<<i)) or 'none')
                                + f' rotation={(count>>8)&255}')
                    elif point == 56:
                        names=('live-renderer','pixel-buffer-transfer-renderer','metal-context',
                               'pixel-transfer-pipeline','black-fill-pipeline','sampler',
                               'texture-cache','completion-queue','submission-queue',
                               'output-rotation-session','intermediate-rotation-session',
                               'camera-transition-ci-context','ci-preheated','force-black-fill-border')
                        detail='stitcher: ' + (', '.join(k for i,k in enumerate(names)
                                                        if count & (1<<i)) or 'none')
                    elif point == 57:
                        if count in (0xfffffb,0xfffffc,0xfffffd,0xfffff9,0xfffff8):
                            detail=f'stitcher input tone={count:#x}'
                        else:
                            detail=(f'stitcher input tone={count:06x} '
                                    f'luma-nibbles={count>>20:x},{(count>>16)&15:x},'
                                    f'{(count>>12)&15:x},{(count>>8)&15:x},'
                                    f'{(count>>4)&15:x},{count&15:x}')
                    elif point == 58:
                        names=('session','src','dst','src-rect','dst-rect','black-fill','src==dst')
                        detail='rotate-transfer call: ' + (', '.join(k for i,k in enumerate(names)
                                                                     if count & (1<<i)) or 'none')
                    elif point == 59:
                        signed=count-0x1000000 if count & 0x800000 else count
                        detail=f'rotate-transfer rc={signed} ({count:#x})'
                    elif point == 61:
                        detail=f'source size={count & 4095}x{count >> 12}'
                    elif point == 62:
                        unavailable={0xfffffc:'not-buffer',0xfffff9:'lock-failed',
                                     0xfffff8:'unsupported-format'}
                        if count in unavailable:
                            detail=f'destination tone={unavailable[count]}'
                        else:
                            detail=(f'destination tone={count:06x} '
                                    f'luma-nibbles={count>>20:x},{(count>>16)&15:x},'
                                    f'{(count>>12)&15:x},{(count>>8)&15:x},'
                                    f'{(count>>4)&15:x},{count&15:x}')
                    elif point == 63:
                        detail=f'destination size={count & 4095}x{count >> 12}'
                    elif 64 <= point <= 71:
                        label=('src-rect-x','src-rect-y','src-rect-w','src-rect-h',
                               'dst-rect-x','dst-rect-y','dst-rect-w','dst-rect-h')[point-64]
                        if count==0x800000:
                            detail=f'{label}=nonfinite'
                        else:
                            signed=count-0x1000000 if count & 0x800000 else count
                            detail=f'{label}={signed/256.0:.3f}'
                    elif point == 73:
                        detail=f'source format low24={count:#08x}'
                    elif point == 74:
                        unavailable={0xfffffc:'not-buffer',0xfffff9:'lock-failed',
                                     0xfffff8:'unsupported-format'}
                        if count in unavailable:
                            detail=f'source tone={unavailable[count]}'
                        else:
                            detail=(f'source tone={count:06x} '
                                    f'luma-nibbles={count>>20:x},{(count>>16)&15:x},'
                                    f'{(count>>12)&15:x},{(count>>8)&15:x},'
                                    f'{(count>>4)&15:x},{count&15:x}')
                    elif point == 75:
                        detail=f'rotation-session property: degrees={count>>16} flipH={(count>>8)&255} flipV={count&255}'
                    elif point in (76, 130, 134):
                        keys=('PortType','ZoomFactor','ValidBufferRect','SensorCropRect',
                              'TotalSensorCropRect','ExposureTime','CurrentFrameRate',
                              'TotalScalingFromPhysicalSensor','ScalingFactor','RawSensorWidth',
                              'RawSensorHeight','SensorID','DigitalZoomRatio','SensorReadoutRect',
                              'FinalCropRect','QuadraBinningFactor','ISPMotionData',
                              'SensorRawValidBufferRect')
                        prefix={130:'attach metadata',134:'assistive-overlay metadata'}.get(point,'metadata')
                        if count==1: detail=f'{prefix}: no api'
                        elif count==2: detail=f'{prefix}: no sample'
                        elif count==4: detail=f'{prefix}: attachment missing'
                        elif count==8: detail=f'{prefix}: no cf api'
                        else:
                            present=', '.join(k for i,k in enumerate(keys) if count & (1<<(6+i)))
                            detail=f'{prefix}: ' + (('nonempty, ' if count&32 else 'empty, ') +
                                                    (present or 'no known keys'))
                    elif point == 60:
                        detail=f'pixel-transfer/stitcher hooks={count:#x}'
                    elif point == 77:
                        detail=f'source buffer width={count}'
                    elif point == 78:
                        detail=f'source buffer height={count}'
                    elif point == 79:
                        detail=f'source format high8={count:#04x}'
                    elif point == 80:
                        detail=f'destination buffer width={count}'
                    elif point == 81:
                        detail=f'destination buffer height={count}'
                    elif point == 82:
                        detail=f'destination format high8={count:#04x}'
                    elif point == 83:
                        detail=f'destination format low24={count:#08x}'
                    elif 84 <= point <= 91:
                        label=('srcRect.x','srcRect.y','srcRect.w','srcRect.h',
                               'dstRect.x','dstRect.y','dstRect.w','dstRect.h')[point-84]
                        if count==0x800000:
                            detail=f'{label}=nonfinite'
                        else:
                            signed=count-0x1000000 if count & 0x800000 else count
                            detail=f'{label}={signed/256.0:.3f}'
                    elif point == 92:
                        detail=f'rotation session degrees={count}'
                    elif point == 93:
                        names=('flipH','flipV','session-api','rotation-valid','session-or-property-error')
                        detail='rotation session flags: ' + (', '.join(k for i,k in enumerate(names)
                                if count & (1<<i)) or 'none')
                    elif point in (119,120,121):
                        label={119:'pixel-transfer input format',120:'image-sink input format',
                               121:'source-attach format'}[point]
                        detail=f'{label} high8={count:#04x}'
                    elif 95 <= point <= 110:
                        labels=('ValidBufferRect.x','ValidBufferRect.y','ValidBufferRect.w','ValidBufferRect.h',
                                'SensorCropRect.x','SensorCropRect.y','SensorCropRect.w','SensorCropRect.h',
                                'TotalSensorCropRect.x','TotalSensorCropRect.y',
                                'TotalSensorCropRect.w','TotalSensorCropRect.h',
                                'FinalCropRect.x','FinalCropRect.y','FinalCropRect.w','FinalCropRect.h')
                        label=labels[point-95]
                        if count==0x800000:
                            detail=f'metadata {label}=nonfinite'
                        else:
                            signed=count-0x1000000 if count & 0x800000 else count
                            detail=f'metadata {label}={signed/256.0:.3f}'
                    elif point in (111,112,113,114,115,116,117):
                        labels=('RawSensorWidth','RawSensorHeight','ZoomFactor','ScalingFactor',
                                'TotalScalingFromPhysicalSensor','CurrentFrameRate','ExposureTime')
                        label=labels[point-111]
                        if count==0x800000:
                            detail=f'metadata {label}=nonfinite'
                        else:
                            detail=f'metadata {label}={count/256.0:.4f}'
                    elif point == 118:
                        names=('AEStable','AFStable','AWBStable','QuadraBinningFactor','SensorID',
                               'PortType','ISPMotionData','SensorRawValidBufferRect')
                        detail='metadata flags: ' + (', '.join(k for i,k in enumerate(names)
                                if count & (1<<i)) or 'none')
                    elif 124 <= point <= 127:
                        labels=('SensorReadoutRect.x','SensorReadoutRect.y',
                                'SensorReadoutRect.w','SensorReadoutRect.h')
                        label=labels[point-124]
                        if count==0x800000:
                            detail=f'metadata {label}=nonfinite'
                        else:
                            signed=count-0x1000000 if count & 0x800000 else count
                            detail=f'metadata {label}={signed/256.0:.3f}'
                    elif point == 122:
                        detail=f'rotate-transfer caller offset={count:#08x}'
                    elif point == 123:
                        names=('valid-rect-restored','raw-valid-rect-restored',
                               'transfer-src-fallback')
                        detail='rect repair: ' + (', '.join(k for i,k in enumerate(names)
                                                           if count & (1<<i)) or 'none')
                    elif point == 131:
                        graph_nodes=('nil','camera-source','fan-out','image-sink','remote-sink',
                                     'stitcher','assistive-overlay','mrc','metadata-detector',
                                     'pixel-transfer','funnel','still-coordinator','face-detection',
                                     'stabilization','video-compressor','still-sink','other')
                        detail='dropped sample output from ' + (
                            graph_nodes[count] if count < len(graph_nodes) else hex(count))
                    elif point == 132:
                        if count in (0xfffffb,0xfffffc,0xfffff9,0xfffff8):
                            detail=f'assistive-overlay input tone={count:#x}'
                        else:
                            detail=(f'assistive-overlay input tone={count:06x} '
                                    f'luma-nibbles={count>>20:x},{(count>>16)&15:x},'
                                    f'{(count>>12)&15:x},{(count>>8)&15:x},'
                                    f'{(count>>4)&15:x},{count&15:x}')
                    elif point == 133:
                        detail=f'assistive-overlay bypass active={"yes" if count & 1 else "no"}'
                    elif point == 136:
                        bits=('class','method','argc4','void','ivar','hook')
                        detail='assistive-overlay hook: ' + (', '.join(k for i,k in enumerate(bits)
                                                                     if count & (1<<i)) or 'none')
                    elif point == 137:
                        bits=('requested-output','width-match','height-match','format-match',
                              'forwarded','wildcard-output')
                        detail='pixel-transfer bypass: ' + (', '.join(k for i,k in enumerate(bits)
                                                                     if count & (1<<i)) or 'none')
                    elif point == 138:
                        bits=('width-method','height-method','format-method',
                              'width-argc2','height-argc2','format-argc2',
                              'width-int','height-int','format-int')
                        detail='pixel-transfer probe: ' + (', '.join(k for i,k in enumerate(bits)
                                                                     if count & (1<<i)) or 'none')
                    elif point == 139:
                        chars=((count>>16)&255,(count>>8)&255,count&255)
                        detail='getter return chars: ' + ','.join(
                            f'{c:#x}({chr(c)})' if 32<=c<127 else f'{c:#x}' for c in chars)
                    elif point == 140:
                        detail=f'outputWidth={count}'
                    elif point == 141:
                        detail=f'outputHeight={count}'
                    elif point == 142:
                        detail=f'outputPixelFormat low24={count:#08x}'
                    elif point == 143:
                        detail=f'outputPixelFormat high8={count:#04x}'
                    elif point == 144:
                        bits=('flipH','flipV','input-crop')
                        detail=(f'live rotation={count&0xff} ' +
                                (', '.join(k for i,k in enumerate(bits) if count & (1<<(i+8))) or 'no-flip-crop'))
                    elif point == 145:
                        detail=f'still capture request count={count}'
                    elif point == 146:
                        detail=f'still prepare capture count={count}'
                    elif point == 147:
                        detail=f'still initiate capture count={count}'
                    elif point == 148:
                        detail=f'device still capture count={count}'
                    elif point == 149:
                        detail=f'still hook trace 149 count={count}'
                    elif point == 150:
                        detail=f'still-coordinator render count={count}'
                    elif point == 151:
                        bits=('coordinator-capture','coordinator-prepare','coordinator-initiate',
                              'device-capture','coordinator-render')
                        detail='still hooks: ' + (', '.join(k for i,k in enumerate(bits)
                                                           if count & (1<<i)) or 'none')
                elif stage in ('query', 'reject'):
                    keys = index.get(value & 0x3fffffff, ())
                    detail = ('set ' if value & (1<<30) else 'get ') + (', '.join(sorted(keys)) or raw)
                elif stage.endswith('-fmt'):
                    detail = f'{value & 0xffffffff:#010x}'
                elif stage.endswith('-size'):
                    detail = f'{value >> 13}x{value & 8191}'
                print(source, identity, stage, detail)
                continue
            replay = re.fullmatch(r'provider (control|created) value=(-?\d+)', message)
            if replay:
                v = int(replay[2])
                if replay[1] == 'created' and v >= 256:
                    message = f'discovery mask={v & (4095 if v>=4096 else 255):#x}'
                elif replay[1] == 'control' and v < 0:
                    stage = {8:'config', 9:'enable', 10:'trigger', 11:'photo',
                             12:'device-init', 13:'ports', 14:'port-result',15:'probe'}.get((v >> 28) & 15)
                    if stage:
                        payload = v & 0x0fffffff
                        if stage == 'probe':
                            step = ('idle','connect','start','waiting','acquire','timeout','bad descriptor',
                                    'release','stop','settled RAW10')[payload >> 24] if payload >> 24 < 10 else 'unknown'
                            message=f'probe: {step} detail={payload & 0xffffff:#x}'
                        elif stage == 'port-result':
                            message = f'{stage} value={(payload ^ 0x08000000) - 0x08000000}'
                        elif stage == 'ports':
                            names = ('wide','ultrawide','tele','depth','front','back','other')
                            message = 'ports: ' + ', '.join(n for i,n in enumerate(names) if payload & (1<<i))
                            if payload & 256:
                                message += ' -> wide retry'
                            if payload & 512:
                                message += ' wrapper retained'
                            if payload & 1024:
                                message += ' -> wrapper fallback'
                            if payload & 2048:
                                message += ' (repaired device map)'
                        else:
                            message = f'{stage} value={payload:#x}'
            match = re.search(r'(?:rejected\[\d+\]=|provider error value=)(\d+)', message)
            if match:
                value = int(match[1])
                names = index.get(value & 0x3fffffff, ())
                message = f'{"set" if value & (1<<30) else "get"} {value} ' + ', '.join(sorted(names))
            if message not in seen:
                print(message)
                seen.add(message)

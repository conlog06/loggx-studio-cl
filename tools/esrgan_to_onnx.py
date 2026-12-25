# Wandelt realesr-general-x4v3.pth (BSD-3, xinntao/Real-ESRGAN) nach ONNX (Gewichte als float16).
# Aufruf: esrgan_to_onnx.py realesr-general-x4v3.pth realesr-general-wdn-x4v3.pth aus.onnx
# Beide Modelle werden 50:50 gemischt (wie „-dn 0.5“ im Original): weniger glattgebügelt.
import zipfile,pickle,sys,collections,numpy as np,onnx
from onnx import helper as H,TensorProto as T,numpy_helper as N
class St: pass
def rebuild(s,off,size,stride,*a):
    d=s[off:off+int(np.prod(size))].reshape(size)
    assert tuple(stride)==tuple(int(np.prod(size[i+1:])) for i in range(len(size))); return d
z=pre=None
class U(pickle.Unpickler):
    def find_class(self,m,n):
        if (m,n)==('collections','OrderedDict'): return collections.OrderedDict
        if (m,n)==('torch._utils','_rebuild_tensor_v2'): return rebuild
        if m=='torch' and n in('FloatStorage','HalfStorage'): return {'FloatStorage':np.float32,'HalfStorage':np.float16}[n]
        raise pickle.UnpicklingError(m+'.'+n)
    def persistent_load(self,p): return np.frombuffer(z.read(f'{pre}/data/{p[2]}'),dtype=p[1])
def load(path):
    global z,pre
    z=zipfile.ZipFile(path); pre=z.namelist()[0].split('/')[0]
    d=U(z.open(f'{pre}/data.pkl')).load(); return d.get('params_ema',d.get('params',d))
d,e=load(sys.argv[1]),load(sys.argv[2])
d={k:(np.asarray(v,np.float32)+np.asarray(e[k],np.float32))/2 for k,v in d.items()}
print(len(d),[ (k,v.shape) for k,v in list(d.items())[:3]+list(d.items())[-2:]])
init=[];nodes=[]
def c(name,a):
    init.append(N.from_array(np.asarray(a,np.float16).copy(),name+'_h')); nodes.append(H.make_node('Cast',[name+'_h'],[name],to=T.FLOAT)); return name
x='in'; last=max(int(k.split('.')[1]) for k in d)
for i in range(last+1):
    w=d[f'body.{i}.weight']
    if w.ndim==4:
        nodes.append(H.make_node('Conv',[x,c(f'w{i}',w),c(f'b{i}',d[f'body.{i}.bias'])],[f'x{i}'],kernel_shape=[3,3],pads=[1]*4))
    else: nodes.append(H.make_node('PRelu',[x,c(f's{i}',w.reshape(-1,1,1))],[f'x{i}']))
    x=f'x{i}'
nodes.append(H.make_node('DepthToSpace',[x],['ps'],blocksize=4,mode='CRD'))
init.append(N.from_array(np.array([1,1,4,4],np.float32),'sc'))
nodes.append(H.make_node('Resize',['in','','sc'],['up'],mode='nearest',coordinate_transformation_mode='asymmetric',nearest_mode='floor'))
nodes.append(H.make_node('Add',['ps','up'],['out']))
g=H.make_graph(nodes,'realesr-general-x4v3',[H.make_tensor_value_info('in',T.FLOAT,[1,3,'h','w'])],[H.make_tensor_value_info('out',T.FLOAT,[1,3,'H','W'])],init)
m=H.make_model(g,opset_imports=[H.make_opsetid('',13)]); m.ir_version=8; onnx.checker.check_model(m); onnx.save(m,sys.argv[3])

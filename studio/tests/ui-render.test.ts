import test from 'node:test';
import assert from 'node:assert/strict';
import {readFile} from 'node:fs/promises';
import {existsSync} from 'node:fs';
import {fileURLToPath} from 'node:url';
import ts from 'typescript';
import {createElement} from 'react';
import {renderToStaticMarkup} from 'react-dom/server';
import {initialState} from '../src/state/studioState.ts';
const cache=new Map<string,string>();
async function moduleUrl(url:URL):Promise<string>{
 const key=url.href;if(cache.has(key))return cache.get(key)!;
 const compiled=ts.transpileModule(await readFile(url,'utf8'),{compilerOptions:{module:ts.ModuleKind.ESNext,jsx:ts.JsxEmit.ReactJSX,target:ts.ScriptTarget.ES2022}}).outputText;
 let text=compiled;
 for(const match of compiled.matchAll(/from ["']([^"']+)["']/g)){
  const spec=match[1];let target:string;
  if(spec.startsWith('.')){let child=new URL(spec,url);if(!existsSync(fileURLToPath(child)))child=new URL(spec+'.tsx',url);if(!existsSync(fileURLToPath(child)))child=new URL(spec+'.ts',url);target=await moduleUrl(child);}else target=import.meta.resolve(spec);
  text=text.replaceAll(`from "${spec}"`,`from "${target}"`).replaceAll(`from '${spec}'`,`from '${target}'`);
 }
 const result='data:text/javascript;base64,'+Buffer.from(text).toString('base64');cache.set(key,result);return result;
}
async function component(path:string,name:string){return (await import(await moduleUrl(new URL('../src/'+path,import.meta.url))))[name];}
test('contextual Inspectors show only relevant data and parameter details',async()=>{
 const Inspector=await component('components/Inspector/Inspector.tsx','Inspector');
 const html=renderToStaticMarkup(createElement(Inspector,{state:initialState()}));assert.doesNotMatch(html,/>Composition</);assert.doesNotMatch(html,/>AMR level</);
 const Param=await component('components/Inspector/ParameterInspector.tsx','ParameterInspector');
 assert.match(renderToStaticMarkup(createElement(Param,{parameter:null})),/Select a parameter/);
 const real=renderToStaticMarkup(createElement(Param,{parameter:{key:'solver',label:'solver',value:'HLLC',raw:'HLLC',line:4,type:'text',options:['hllc']}}));
 assert.match(real,/Source line/);assert.match(real,/HLLC/);assert.match(real,/Allowed values/);assert.doesNotMatch(real,/Density/);
});
test('parameter usage comes from Core inspection and is not inferred from the key',async()=>{
 const Param=await component('components/Inspector/ParameterInspector.tsx','ParameterInspector');
 const parameter={key:'rho0',label:'rho0',value:'1',raw:'1',line:1,type:'float'};
 for(const usage of ['simulation','verification']){
  const html=renderToStaticMarkup(createElement(Param,{parameter:{...parameter,parsed:{usage}}}));
  assert.match(html,new RegExp('Core parameter usage</dt><dd>'+usage+'</dd>'));
 }
 const html=renderToStaticMarkup(createElement(Param,{parameter}));
 assert.match(html,/Core parameter usage<\/dt><dd>Unavailable<\/dd>/);
});
test('controls preserve raw fallback, bool tri-state and exact numeric values',async()=>{
 const Control=await component('components/ParameterPanel/ConfigControl.tsx','ConfigControl');
 const render=(props:object)=>renderToStaticMarkup(createElement(Control,{name:'custom',value:'',onChange:()=>{},...props}));
 assert.match(render({name:'solver',value:'future'}),/Unknown \/ raw value/);
 assert.match(render({name:'use_burn',value:'true',meta:{type:'bool'}}),/type="checkbox"/);
 assert.match(render({name:'use_nse',value:'auto',meta:{type:'text',options:['true','false','auto']}}),/<select/);
 assert.match(render({name:'tmax',value:'1.23456789e-8',meta:{type:'float'}}),/value="1.23456789e-8"/);
 const ranged=render({name:'refine_threshold',value:'0.7654321',meta:{type:'float',range:[0,1]}});assert.match(ranged,/type="range"/);assert.match(ranged,/value="0.7654321"/);
 assert.doesNotMatch(render({value:'0.5'}),/type="range"/);
});

test('Local Host area is optional and disconnected without changing existing modes',async()=>{
 const Panel=await component('host/ProjectPanel.tsx','ProjectPanel');const html=renderToStaticMarkup(createElement(Panel));assert.match(html,/Connect Local Host/);assert.match(html,/Not connected/);assert.match(html,/Refresh Project State/);assert.doesNotMatch(html,/Connected/);assert.match(html,/Config lifecycle/);
});

test('runtime schema sections cover all standard controls and keep separate EOS paths',async()=>{
 const Catalog=await component('components/ParameterPanel/StandardCatalog.tsx','StandardCatalog');
 const schema=JSON.parse(await readFile(new URL('./fixtures/mainline-config-schema.json',import.meta.url),'utf8'));
 const props={schema,values:{},inspection:undefined,pathChecks:undefined,errors:{},onEdit:()=>{},onSelect:()=>{}};
 const html=renderToStaticMarkup(createElement(Catalog,props));
 const rendered=[...html.matchAll(/data-standard-key="([^"]+)"/g)].map(m=>m[1]);
 assert.deepEqual(rendered.sort(),schema.parameters.filter((p:{aliasOf?:string})=>!p.aliasOf).map((p:{key:string})=>p.key).sort());
 assert.equal(new Set(rendered).size,rendered.length);
 for(const text of ['Network ODE / Advanced','Adaptive Mesh Refinement (AMR)','Checkpoint / Restart','eos_helm_table_path','eos_table_path'])assert.ok(html.includes(text),text);
 assert.doesNotMatch(html,/Unit not provided · not-applicable/);
});
test('a missing model shows the Core default without replacing explicit invalid or unavailable input', async()=>{
 const Catalog=await component('components/ParameterPanel/StandardCatalog.tsx','StandardCatalog');
 const schema=JSON.parse(await readFile(new URL('./fixtures/mainline-config-schema.json',import.meta.url),'utf8'));
 const backend=schema.parameters.find((p:{key:string})=>p.key==='compute_backend');
 schema.parameters=schema.parameters.filter((p:{key:string})=>p.key!=='hydro_model');
 schema.parameters.push({...backend,key:'hydro_model',allowedDefault:{value:'newtonian',source:'documented-default'},
  options:{caseSensitive:false,choices:[
   {value:'newtonian',displayName:'Newtonian',acceptedNames:['newtonian'],available:true},
   {value:'srhd',displayName:'Special relativistic (SRHD)',acceptedNames:['srhd'],available:false,unavailableReason:'Unavailable in this release.'},
  ]}});
 const render=(values:Record<string,string>)=>{
  const html=renderToStaticMarkup(createElement(Catalog,{schema,values,errors:{},onEdit:()=>assert.fail('unexpected write'),onSelect:()=>{}}));
  return html.match(/<select aria-label="hydro_model"[^>]*>(.*?)<\/select>/)?.[1]??'';
 };
 assert.match(render({}),/<option value="" disabled="" selected="">Newtonian \(default\)/);
 assert.match(render({hydro_model:'NEWTONIAN'}),/value="newtonian" selected="">Newtonian</);
 assert.match(render({hydro_model:'srhd'}),/value="srhd" disabled=""[^>]*selected=""/);
 for(const bad of ['', 'newtonain'])assert.match(render({hydro_model:bad}),/Unknown \/ raw value/);
});
test('disconnected workflow disables all execution and retains the terminal drawer',async()=>{
 const Provider=await component('host/BuildProvider.tsx','BuildProvider');
 const Bar=await component('components/WorkflowBar.tsx','WorkflowBar');
 const Core=await component('state/coreParameters.tsx','CoreParameterProvider');
 const html=renderToStaticMarkup(createElement(Provider,null,createElement(Core,null,createElement(Bar))));
 for(const name of ['Configure','Build','Update Preview','Run','Restart from checkpoint'])assert.match(html,new RegExp('<button disabled=""[^>]*>'+name+'</button>'));
 assert.match(html,/closing this drawer does not cancel tasks/);
 assert.match(html,/No build output/);
 assert.match(html,/id="workflow-terminal"[^>]*hidden/);
});

test('raw Init composition labels Core species indices without normalization or field claims',async()=>{
 const Probe=await component('components/Workflow/InitProbe.tsx','InitProbe');
 const data={kind:'initial-primitive-probe',sampleCount:1,valueLocation:'actual Init output',sampling:'sparse points',velocityBasis:'native orthonormal',completeFieldCoverage:false,
  samples:[{cartesianPosition:[.25,0,0],positionUnit:'cm',thermodynamicInput:'pressure',fields:[],massFractions:[-0,.375],massFractionUnit:'1'}]};
 const state={species:[{index:0,name:'background'},{index:1,name:'tracer'}]};
 const before=JSON.stringify({data,state});
 const html=renderToStaticMarkup(createElement(Probe,{data,state}));
 assert.match(html,/<td>0<\/td><td>background<\/td><td>-0<\/td><td>1<\/td>/);
 assert.match(html,/<td>1<\/td><td>tracer<\/td><td>0.375<\/td><td>1<\/td>/);
 assert.match(html,/not a full composition field/);
 assert.equal(JSON.stringify({data,state}),before);
 const empty=structuredClone(data);empty.samples[0].massFractions=[];
 assert.match(renderToStaticMarkup(createElement(Probe,{data:empty,state:{species:[]}})),/No species registered by Core/);
});

test('production workspace choices exclude illustrations while explicit debug routes remain',async()=>{
 const {initialWorkspace,workspaceOptions}=await import('../src/data/workspacePresentation.ts');
 assert.equal(initialWorkspace(),'config');
 assert.deepEqual(workspaceOptions.map(option=>option.value),['config','plotfile']);
 assert.equal(initialWorkspace('?demo=cellular'),'cellular');
 assert.equal(initialWorkspace('?demo=hotspot'),'mock');
 assert.equal(initialWorkspace('?demo=unknown'),'config');
});
test('header uses selected model, actual parameter filename and unsaved state once',async()=>{
 const Header=await component('components/WorkspaceHeader.tsx','WorkspaceHeader');
 const Core=await component('state/coreParameters.tsx','CoreParameterProvider');
 const html=renderToStaticMarkup(createElement(Core,null,createElement(Header,{source:'config',onSource:()=>{},debugSamples:false,copy:{filename:'my-input.par',text:'cfl=0.4',valid:true,dirty:true}})));
 assert.match(html,/>Sod</);
 assert.equal((html.match(/>my-input.par</g)??[]).length,1);
 assert.match(html,/>Unsaved</);
 assert.match(html,/aria-label="Workspace"/);
 assert.equal((html.match(/<option/g)??[]).length,2);
 assert.doesNotMatch(html,/Real config|Working copy|REAL CONFIG|Hotspot demo|Cellular snapshot/);
 const plot=renderToStaticMarkup(createElement(Core,null,createElement(Header,{source:'plotfile',onSource:()=>{},debugSamples:false,copy:null})));
 assert.match(plot,/Read only/);assert.doesNotMatch(plot,/>Unsaved</);
});

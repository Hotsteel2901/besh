type Lexer = {
  memory: WebAssembly.Memory
  _initialize(): void
  begin(): number
  next(): number
  position(): number
  word(): number
}
export type Token = {raw:string, value:string, operator:boolean}
const encode = new TextEncoder()
const decode = new TextDecoder()
export async function loadLexer(){
  const bytes = await (await fetch('/besh/lexer.wasm')).arrayBuffer()
  const deny = () => 8 // WASI EBADF, no host descriptors
  const {instance} = await WebAssembly.instantiate(bytes, {wasi_snapshot_preview1:{
    fd_close:deny, fd_write:deny, fd_seek:deny, poll_oneoff:deny,
    proc_exit(){throw Error("Wasm limit")}
  }})
  const lexer = instance.exports as unknown as Lexer
  lexer._initialize()
  return (source:string) => {
    const data = encode.encode(source+'\0')
    if(data.length>8193 || source.includes('\0')) throw Error('8 KiB limit')
    const start = lexer.begin()
    new Uint8Array(lexer.memory.buffer).set(data,start)
    const tokens:Token[]=[]
    let offset=0
    for(;;){
      const type=lexer.next()
      if(!type) return tokens
      if(type<0 || tokens.length>=256) throw Error('Syntax / token limit')
      const mem=new Uint8Array(lexer.memory.buffer)
      const ptr=lexer.word()
      const value=decode.decode(mem.subarray(ptr,mem.indexOf(0,ptr)))
      const raw=decode.decode(data.slice(offset,lexer.position()))
      offset=lexer.position()
      tokens.push({raw,value,operator:type===2})
    }
  }
}
export const commands=['echo','pwd','ls','cd','cat','mkdir','upper','sort','wc','abbr','help']
const bounded=(s:string)=>{
  if(s.length>32768) throw Error('32 KiB limit')
  return s
}
export class Session {
  cwd='/work'
  dirs=new Set(['/','/work','/work/src'])
  files=new Map([['/work/src/hello.c','#include <stdio.h>\nint main(void) { puts("Hello, Besh"); }\n']])
  vars=new Map([['HOME','/work']])
  aliases=new Map<string,string[]>()
  path(name:string){
    const parts:string[]=[]
    for(const p of (name.startsWith('/')?name:this.cwd+'/'+name).split('/')){
      if(p==='..') parts.pop()
      else if(p && p!=='.') parts.push(p)
    }
    return bounded('/'+parts.join('/'))
  }
  run(tokens:Token[]){
    let input='', output='', args:string[]=[], dest='', append=false, redirect=false, pipe=false
    const execute=()=>{
      let [cmd,...rest]=args
      args=[]
      if(this.aliases.has(cmd)) [cmd,...rest]=[...this.aliases.get(cmd)!,...rest]
      const arg=rest[0]
      const path=this.path(arg||'/work')
      const text=bounded(rest.join(' '))
      let value=''
      if(/^[a-zA-Z_]\w*=/.test(cmd) && !rest.length){
        this.vars.set(cmd.slice(0,cmd.indexOf('=')),cmd.slice(cmd.indexOf('=')+1))
      } else switch(cmd){
        case 'help': value=commands.join(' ')+'\n'; break
        case 'echo': value=text+'\n'; break
        case 'pwd': value=this.cwd+'\n'; break
        case 'mkdir': if(!arg || this.dirs.has(path)||this.files.has(path)) throw Error('mkdir: '+path)
          this.dirs.add(path); break
        case 'cd': if(!this.dirs.has(path)) throw Error('cd: '+path)
          this.cwd=path; break
        case 'ls': {
          const root=(arg?path:this.cwd).replace(/\/$/,'')+'/'
          value=[...this.dirs,...this.files.keys()].filter(p=>p.startsWith(root)&&p!==root&&!p.slice(root.length).includes('/'))
            .map(p=>p.slice(root.length)+(this.dirs.has(p)?'/':'')).sort().join('  ')+'\n'
          break
        }
        case 'cat': if(arg && !this.files.has(path)) throw Error('cat: '+path)
          value=arg?this.files.get(path)!:input; break
        case 'upper': value=input.toUpperCase(); break
        case 'sort': value=input.trimEnd().split('\n').sort().join('\n')+'\n'; break
        case 'wc': value=String(rest[0]==='-l'?input.split('\n').length-1:input.trim().split(/\s+/).filter(Boolean).length)+'\n'; break
        case 'abbr': if(arg!=='-a'||rest.length<3) throw Error('abbr -a NAME COMMAND')
          this.aliases.set(rest[1],rest.slice(2).join(' ').split(/\s+/)); break
        default: throw Error('Sandbox · '+cmd+' ?  → help')
      }
      if(dest){
        if(this.dirs.has(dest)) throw Error(dest)
        this.files.set(dest,bounded((append?this.files.get(dest)||'':'')+value))
        value=''
      }
      dest=''; append=false
      if(this.files.size+this.dirs.size+this.vars.size+this.aliases.size>128) {
        Object.assign(this,new Session())
        throw Error('128 entries · reset')
      }
      return bounded(value)
    }
    for(const {operator,value} of [...tokens,{operator:true,value:';'}]){
      if(operator){
        if(redirect) throw Error('> ?')
        if(value==='>' || value==='>>'){redirect=true; append=value==='>>';continue}
        if(!['|',';','\n'].includes(value)) throw Error('Sandbox · '+value)
        if(!args.length){
          if(value==='|'||pipe) throw Error('| ?')
          continue
        }
        input=execute()
        pipe=value==='|'
        if(!pipe){output=bounded(output+input);input=''}
      } else {
        const word=bounded(value.replace(/\\(.)|\$\{(\w+)\}/g,(_,literal,name)=>literal??this.vars.get(name)??''))
        if(redirect){dest=this.path(word);redirect=false}
        else args.push(word)
      }
    }
    return output.trimEnd()
  }
}

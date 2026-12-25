"use client"
import {useEffect,useRef,useState} from "react"
import {commands,loadLexer,Session,Token} from "../sandbox"

export default function Console({zh}:{zh:boolean}){
  const session=useRef(new Session())
  const lexer=useRef<Awaited<ReturnType<typeof loadLexer>>|null>(null)
  const edit=useRef<HTMLTextAreaElement>(null)
  const log=useRef<HTMLDivElement>(null)
  const [status,setStatus]=useState("…")
  const [history,setHistory]=useState<string[]>([])
  const [lines,setLines]=useState<string[]>([])
  const [index,jump]=useState(0)
  const [source,set]=useState('echo "Hello, Besh" | upper')
  const [end,atEnd]=useState(true)
  const [tokens,mark]=useState<Token[]>([])
  const [menu,show]=useState('')
  const [invalid,error]=useState(false)
  useEffect(()=>{
    let alive=true
    loadLexer().then(scan=>{
      if(!alive)return
      lexer.current=scan
      const s=session.current
      const examples=['cd src','ls','cat hello.c']
      setLines(examples.map(c=>'❯ '+c+'\n'+s.run(scan(c))))
      setStatus("WASM")
    }).catch(()=>setStatus('WASM ×'))
    return ()=>{alive=false}
  },[])
  useEffect(()=>{
    if(!lexer.current)return
    try{mark(lexer.current(source));error(false)}catch{mark([]);error(true)}
    show('')
  },[source,status])
  useEffect(()=>{if(log.current)log.current.scrollTop=log.current.scrollHeight},[lines])
  const suggestion=source && end && [...history].reverse().find(h=>h.startsWith(source)&&h!==source)
  function run(){
    if(!lexer.current || !source.trim())return
    let answer=''
    try{answer=session.current.run(lexer.current(source))}
    catch(e){answer='× '+(e instanceof Error?e.message:String(e))}
    setLines(prev=>[...prev.slice(-30),'❯ '+source+(answer?'\n'+answer:'')])
    const next=[...history.filter(h=>h!==source).slice(-99),source]
    setHistory(next);jump(next.length);set('');edit.current?.focus()
  }
  return <section id="play" className="console" aria-label="Playground">
    <div className="bar"><b>● &nbsp;{zh?'交互实验室':'PLAYGROUND'}</b><span>{session.current.cwd}</span><span>{status}</span></div>
    <div className="log" ref={log} role="log">{lines.map((line,i)=><pre key={i}><strong>{line.split('\n')[0]}</strong>{line.slice(line.split('\n')[0].length)}</pre>)}</div>
    <div className="entry"><b>❯</b><div className="field">
      <pre aria-hidden>{invalid?<em>{source}</em>:tokens.length?tokens.map((t,i)=><span className={t.operator?'op':i===0||tokens[i-1].operator?'cmd':'arg'} key={i}>{t.raw}</span>):source}<span className="ghost">{suggestion&&suggestion.slice(source.length)}</span></pre>
      <textarea id="command" ref={edit} value={source} aria-label={zh?'输入命令':'Command'} rows={Math.min(5,source.split('\n').length)} maxLength={8192} spellCheck={false} autoCapitalize="none" autoCorrect="off"
        onSelect={e=>atEnd(e.currentTarget.selectionStart===source.length)}
        onChange={e=>{set(e.target.value);jump(history.length)}}
        onKeyDown={e=>{
          if(e.nativeEvent.isComposing)return
          if(e.key==='Enter'&&!e.shiftKey){e.preventDefault();run()}
          if(e.key==='ArrowRight'&&suggestion){e.preventDefault();set(suggestion)}
          if(['ArrowUp','ArrowDown'].includes(e.key)&&!source.includes('\n')){
            e.preventDefault()
            const n=Math.min(history.length,Math.max(0,index+(e.key==='ArrowUp'?-1:1)))
            jump(n);set(history[n]||'')
          }
          if(e.key==='Tab'&&!e.shiftKey&&source&&end){
            const word=source.split(/\s/).pop()||''
            const paths=[...session.current.files.keys(),...session.current.dirs].map(p=>p.split('/').pop()||'')
            const matches=[...new Set([...commands,...paths].filter(p=>p&&p.startsWith(word)))]
            if(matches.length){e.preventDefault(); if(matches.length===1)set(source+matches[0].slice(word.length)); else show(matches.join('  '))}
          }
        }}/>
    </div><button onClick={run} disabled={status!=='WASM'}>{zh?'运行':'Run'} ↵</button></div>
    <div className="trace">{menu||<> <span>LEXER.C</span> → {tokens.length} TOKENS → {zh?'虚拟文件系统':'VIRTUAL FS'}</>}</div>
  </section>
}

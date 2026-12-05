import com.kytyps5.android.PresentationOptions as P
fun main() {
 val entries=P.entries
 val keys=listOf("KYTY_UPSCALER","KYTY_SHARPEN","KYTY_AA","KYTY_POSTFX","KYTY_FRAMEGEN","KYTY_MESH_PATH","KYTY_MESH_MERGE","KYTY_STATE_SHADOW")
 var cases=0
 fun walk(i:Int,values:List<String>) {
  if(i<entries.size){ for(choice in entries[i].choices) walk(i+1,values+choice.first);return }
  for(mask in listOf(0,85,170,255)){
   val globals=entries.associate { it.key to it.choices.last().first }
   val over=entries.indices.filter { mask and (1 shl it)!=0 }.associate { entries[it].key to values[it] }
   val base=arrayOf("--game-patch","fixture.json","--env","CUSTOM=42","--env","KYTY_FRAMEGEN=9","--env","KYTY_UPSCALER=wrong")
   val env=P.env({k,d->globals[k]?:d},over)
   val out=P.applyToArgs(base,env.toTypedArray()).toList()
   check(out.take(4)==base.take(4))
   val pairs=out.drop(4).chunked(2);check(pairs.all { it.size==2 && it.first()=="--env" })
   val actual=pairs.associate { it.last().substringBefore("=") to it.last().substringAfter("=") }
   check(actual.size==9 && pairs.size==9)
   for(k in entries.indices){
    val expected=if(mask and (1 shl k)!=0)values[k] else globals.getValue(entries[k].key)
    if(k==4){check(actual[keys[k]]==(if(expected=="0")"0" else "1"));check(actual["KYTY_FRAMEGEN_MAX"]==(if(expected=="0")"1" else expected))}
    else check(actual[keys[k]]==expected)
   }
   cases++
  }
 }
 walk(0,emptyList())
 check(P.normalize(mapOf("bogus" to "1","upscaler" to "bad")).isEmpty())
 check(P.resolve({_,_->"bad"},mapOf("upscaler" to "bad"))==entries.associate { it.key to it.fallback })
 println("presentation inheritance, merging, unrelated arguments: $cases cases")
}
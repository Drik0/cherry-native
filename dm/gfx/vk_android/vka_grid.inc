// Record the same allocation at registration, first upload,
// paint and use. No guest bytes or images are written to the log.
int vka_grid_enabled;
_Thread_local struct grid_tag vka_grid_tag;
#define GU(x) ((unsigned long long)(x))
static _Atomic unsigned grid_lines[4], grid_producer_miss;
static int grid_line(unsigned k) {
    return atomic_fetch_add_explicit(grid_lines+k,1,memory_order_relaxed) < (k==0 ? 1800u : 900u);
}
static void grid_frame(void) {
    if (!vka_grid_enabled || vka_frame()%300) return;
    static uint64_t start, previous;
    uint64_t now = now_ns();
    if (!start) start = now;
    if (previous && now - previous < 1000000000ull) return;
    previous = now;
    VLOG("grid floor2 frame=%llu elapsed_ms=%llu", GU(vka_frame()), GU((now-start)/1000000));
    unsigned n[4];
    for (int i=0;i<4;i++) n[i]=atomic_exchange(grid_lines+i,0);
    VLOG("grid frame=%llu events=%u copy=%u probe=%u missed=%u limits=1800/900/900 producer_miss=%u",GU(vka_frame()),n[0],n[1],n[2],n[3],atomic_exchange(&grid_producer_miss,0));
}
int vka_grid_desc(unsigned w,unsigned h,unsigned fmt,unsigned levels) {
    return vka_grid_enabled && w==260 && h==260 && (fmt==0xd || fmt==0xa || fmt==0x4b);
}
int vka_grid_match(const vka_img *im) {
    return im && vka_grid_desc(im->d.width,im->d.height,im->d.format,im->d.levels);
}
static uint64_t grid_hash(const void *p,size_t n,int *any) {
    const uint8_t *s=p;
    uint64_t a=0,h=0x43b0d7e5u;
    for (; n>=8; n-=8,s+=8) {
        uint64_t x;
        memcpy(&x,s,8);
        a|=x;
        h=(h^x)*0x100000001b3ull;
    }
    while (n--) { a|=*s; h=(h^*s++)*0x100000001b3ull; }
    *any=!!a;
    return h;
}
// Recent address records under g_tmu. No retained pointers to renderer objects.
typedef struct { uint64_t lo,n,id; } grid_range;
static grid_range grid_ranges[256];
static unsigned grid_next;
static void grid_remember(uint64_t id,const void *p,uint64_t n) {
    if (!p || !n) return;
    grid_ranges[grid_next++%256]=(grid_range){(uintptr_t)p,n,id};
}
static void grid_copy(uint64_t src,uint64_t dst,uint64_t n,int backed) {
    if (!vka_grid_enabled) return;
    uint64_t in=0,out=0,len=0;
    for (unsigned i=0;i<256 && i<grid_next;i++) {
        grid_range r=grid_ranges[(grid_next-1-i)%256];
        if (!in && vktl_ranges_overlap(src,n,r.lo,r.n)) { in=r.id; len=r.n; }
        if (!out && vktl_ranges_overlap(dst,n,r.lo,r.n)) out=r.id;
        if (in && out) break;
    }
    if ((in||out) && grid_line(1))
        VLOG("grid f=%llu copy src=%#llx dst=%#llx n=%#llx in=%llu len=%#llx out=%llu backed=%d fence=%llu",
            GU(vka_frame()),GU(src),GU(dst),GU(n),GU(in),GU(len),GU(out),backed,GU(vka_rp_fence()));
}
// Replay records only immutable values. The command using the image already
// protects its handle through this submission. Read coherent slots after its
// fence, never wait in the trace or retain a texture across submissions.
enum { GRID_SLOTS=48, GRID_SIZE=416*1024 };
typedef struct {
    _Atomic int busy;
    vka_span host;
    VkImage img;
    uint64_t serial,frame,fence,mem,gen,stamp;
    int dirty;
    struct grid_tag tag;
    unsigned w,h,bpb,n,fmt,first,layer,paint,gpu;
    unsigned offsets[17],bytes[16];
    nvn_texdesc desc;
    VkBuffer storage,guard;
    VkDeviceSize storage_off,guard_off;
    unsigned storage_bytes,checks;
} grid_job;
static grid_job grid_jobs[GRID_SLOTS];
static grid_job *grid_pending[GRID_SLOTS];
static unsigned grid_count,grid_recorded;
static void grid_done(void *arg) {
    grid_job *j=arg;
    unsigned nz=0;
    uint64_t hash=0,h0=0;
    for (unsigned i=0;i<j->n;i++) {
        int any;
        uint64_t h=grid_hash(j->host.ptr+j->offsets[i],j->bytes[i],&any);
        nz|=(unsigned)any<<i;
        if (!i) h0=h;
        hash=(hash^h)*0x100000001b3ull;
    }
    VLOG("grid f=%llu %s id=%llu mem=%#llx fmt=%#x w=%u lv=%u+%u layer=%u gpu=%u shader=%016llx tid=%d binding=%u stage=%d nz=%#x top=%016llx hash=%016llx fence=%llu gen=%llu stamp=%llu dirty=%d",
         GU(j->frame),j->paint?"producer":"bound",GU(j->serial),GU(j->mem),j->fmt,j->w,j->first,j->n,j->layer,j->gpu,
         GU(j->tag.key),j->tag.tid,j->tag.binding,j->tag.stage,nz,GU(h0),GU(hash),GU(j->fence),GU(j->gen),GU(j->stamp),j->dirty);
    if (j->storage_bytes) {
        const uint8_t *storage=j->host.ptr+j->offsets[j->n];
        const uint8_t *guard=storage+j->storage_bytes;
        unsigned hit=0, valid=1;
        for (unsigned i=0;i<j->checks;i++) {
            uint32_t pair[2];
            memcpy(pair,guard+8*i,sizeof pair);
            hit|=pair[0]&pair[1];
        }
        // The image hashes above are final. Reuse that space to decode
        // the separate snapshot of the bytes a CPU copy would actually read.
        uint64_t packed=0,top=0;
        for (unsigned i=0;i<j->n;i++) {
            unsigned w=j->w>>i;
            if (nvn_deswizzle(&j->desc,i,0,storage,j->host.ptr,(w?w:1)*j->bpb)) { valid=0; break; }
            int any;
            uint64_t h=grid_hash(j->host.ptr,j->bytes[i],&any);
            if (!i) top=h;
            packed=(packed^h)*0x100000001b3ull;
        }
        VLOG("grid f=%llu writeback id=%llu fence=%llu checks=%u hit=%u match=%d top=%016llx hash=%016llx",
             GU(j->frame),GU(j->serial),GU(j->fence),j->checks,!!hit,valid?(packed==hash):-1,GU(top),GU(packed));
    }
    atomic_store_explicit(&j->busy,0,memory_order_release);
}
static void grid_queue(const vka_img *im,int paint,unsigned lv,unsigned layer) {
    if (!vka_grid_match(im) || !im->inited || !im->img || im->samples!=1 || im->depth!=1 ||
        im->m.z || im->rs || im->aspect!=VK_IMAGE_ASPECT_COLOR_BIT || im->f.bw!=1 || im->f.bh!=1 ||
        !(im->usage&VK_IMAGE_USAGE_TRANSFER_SRC_BIT) || lv>=im->levels || layer>=im->layers ||
        im->w>512 || im->h>512 || !im->f.bpb || im->f.bpb>4) return;
    struct grid_tag t=paint?(struct grid_tag){0}:vka_grid_tag;
    uint64_t frame=vka_frame();
    if (lv || im->d.format!=0xd || im->levels<2) return;
    unsigned n=im->levels-lv;
    if (!n || n>16) return;
    static struct grid_seen { uint64_t id,frame,write,stamp; unsigned key; } seen[4096];
    unsigned key=paint?0x10000u*paint+lv:t.binding+1;
    unsigned index=(im->serial*131+key*13+layer)%4096;
    struct grid_seen *s=&seen[index];
    for (unsigned i=0; i<4; ++i) {
        struct grid_seen *entry=&seen[(index+i)%4096];
        if (entry->id==im->serial && entry->key==key) {
            if (entry->write==im->gpu_last && entry->stamp==im->stamp &&
                (frame-entry->frame < 300u)) return;
            s=entry;
            break;
        }
        if (entry->frame<s->frame) s=entry;
    }
    if (grid_count==GRID_SLOTS) { grid_line(3); return; }
    grid_job *j=NULL;
    for (unsigned i=0;i<(paint==2 ? GRID_SLOTS : 16u);i++)
        if (!atomic_exchange_explicit(&grid_jobs[i].busy,1,memory_order_acquire)) { j=grid_jobs+i; break; }
    if (!j) { grid_line(3); return; }
    j->serial=im->serial; j->frame=frame; j->mem=(uintptr_t)im->mem; j->img=im->img; j->gpu=im->gpu_owned;
    j->gen=im->pgen; j->stamp=im->stamp; j->dirty=-1;
    if (im->span && im->track && !im->gpu_owned) {
        size_t lo=0,hi=0;
        j->dirty=nvn_dirty_bounds_since(im->span,im->mem,im->L.size,im->stamp,&lo,&hi);
    }
    j->tag=t; j->w=im->w; j->h=im->h; j->fmt=im->d.format; j->bpb=im->f.bpb;
    j->n=n; j->paint=paint; j->first=lv; j->layer=layer; j->offsets[0]=0;
    j->storage_bytes=j->checks=0;
    for (unsigned i=0;i<n;i++) {
        unsigned w=j->w>>(lv+i), h=j->h>>(lv+i);
        j->bytes[i]=(w?w:1)*(h?h:1)*j->bpb;
        j->offsets[i+1]=j->offsets[i]+((j->bytes[i]+3)&~3u);
    }
    if (j->offsets[n]>GRID_SIZE || !grid_line(2)) { grid_line(3); atomic_store(&j->busy,0); return; }
    *s=(struct grid_seen){im->serial,frame,im->gpu_last,im->stamp,key};
    grid_pending[grid_count++]=j;
}
static void grid_producer(const vka_img *im,const vka_span *s,uint64_t bytes,unsigned checks) {
    unsigned before=grid_count;
    grid_queue(im,2,0,0);
    if (grid_count==before) {
        if (vka_grid_match(im) && im->d.format==0xd && im->levels==9) atomic_fetch_add(&grid_producer_miss,1);
        return;
    }
    grid_job *j=grid_pending[before];
    if (j->offsets[j->n]+bytes+8ull*checks>GRID_SIZE ||
        !vka_addr((uintptr_t)im->mem,bytes,&j->storage,&j->storage_off,NULL)) { grid_line(3); return; }
    j->desc=im->d;
    j->storage_bytes=bytes;
    j->guard=s->buf; j->guard_off=s->off+bytes; j->checks=checks;
}
static void grid_bound(vka_img *im) {
    if (vka_grid_tag.tid && im) grid_queue(im->par?im->par:im,0,im->lvk,0);
}
void vka_grid_flush(VkCommandBuffer cb) {
    if (grid_recorded==grid_count) return;
    vka_barrier(cb);
    while (grid_recorded<grid_count) {
        grid_job *j=grid_pending[grid_recorded++];
        if (!j->host.buf && !vka_static(GRID_SIZE,16,&j->host)) { if (j->paint==2) atomic_fetch_add(&grid_producer_miss,1); grid_line(3); j->n=0; continue; }
        VkBufferImageCopy r[16];
        for (unsigned i=0;i<j->n;i++) {
            unsigned l=j->first+i,w=j->w>>l,h=j->h>>l;
            r[i]=(VkBufferImageCopy){j->host.off+j->offsets[i],0,0,{VK_IMAGE_ASPECT_COLOR_BIT,l,j->layer,1},{0,0,0},{w?w:1,h?h:1,1}};
        }
        vk.vkCmdCopyImageToBuffer(cb,j->img,VK_IMAGE_LAYOUT_GENERAL,j->host.buf,j->n,r);
        if (j->storage_bytes) {
            VkDeviceSize off=j->host.off+j->offsets[j->n];
            VkBufferCopy c={j->storage_off,off,j->storage_bytes};
            vk.vkCmdCopyBuffer(cb,j->storage,j->host.buf,1,&c);
            if (j->checks) {
                c=(VkBufferCopy){j->guard_off,off+j->storage_bytes,8u*j->checks};
                vk.vkCmdCopyBuffer(cb,j->guard,j->host.buf,1,&c);
            }
        }
    }
    vka_barrier(cb);
}
void vka_grid_commit(uint64_t fence) {
    for (unsigned i=0;i<grid_count;i++) {
        grid_job *j=grid_pending[i];
        j->fence=fence;
        if (fence && i<grid_recorded && j->n) vka_after(fence,grid_done,j);
        else atomic_store(&j->busy,0);
    }
    grid_recorded=grid_count=0;
}
static void grid_overlap(const vka_img *im,const vka_img *other,int reader,int copy) {
    if (!vka_grid_match(im) || !grid_line(1)) return;
    VLOG("grid f=%llu overlap id=%llu other=%llu verdict=%s copy=%d at=%#llx+%#llx lv=%u "
         "pool=%d gen=%llu track=%d last=%llu prod=%llu upload=%llu write=%llu gpu=%d dirty=%d pending=%d",
         GU(vka_frame()),GU(im->serial),GU(other->serial),reader?"reader":"block",copy,
         GU((uintptr_t)other->mem),GU(other->L.size),other->levels,other->pool==im->pool,GU(other->pgen),
         other->track,GU(other->last_frame),GU(im->wr_frame),GU(other->first_fence),GU(im->gpu_first),
         other->gpu_owned,other->cpu_dirty,other->wb_pending);
}
static void grid_storage(const vka_img *im,const char *why) {
    // A neighbouring fault can unlock several pages. Record the tracker
    // state without reading or protecting memory the CPU may be reusing.
    if (strncmp(why,"producer_",9) || !vka_grid_match(im) || !im->span || !grid_line(1)) return;
    size_t lo=0,hi=0;
    int dirty=nvn_dirty_bounds_since(im->span,im->mem,im->L.size,im->stamp,&lo,&hi);
    char detail[560];
    nvn_dirty_debug(im->span,im->mem,im->L.size,im->stamp,detail,sizeof detail);
    VLOG("grid f=%llu tracker id=%llu when=%s dirty=%d lo=%#zx hi=%#zx block=%llu wb=%llu %s",
         GU(vka_frame()),GU(im->serial),why,dirty,lo,hi,GU(nvn_dirty_block_bytes()),GU(im->wb_fence),detail);
}
static void grid_register(int id,const tex_t *prev,const tex_t *t) {
    if (prev->serial==t->serial || !vka_grid_desc(t->d.width,t->d.height,t->d.format,t->d.levels)) return;
    if (t->d.format==0xd && t->d.levels==9) {
        for (unsigned i=0;i<256 && i<grid_next;i++) {
            grid_range r=grid_ranges[(grid_next-1-i)%256];
            if (r.id==t->serial || !vktl_ranges_overlap((uintptr_t)t->mem,t->L.size,r.lo,r.n)) continue;
            if (grid_line(0)) VLOG("grid f=%llu prior id=%llu mem=%p other=%llu at=%#llx+%#llx",GU(vka_frame()),GU(t->serial),t->mem,GU(r.id),GU(r.lo),GU(r.n));
            break;
        }
    }
    grid_remember(t->serial,t->mem,t->L.size);
    if (grid_line(0)) VLOG("grid f=%llu register id=%llu mem=%p n=%#llx slot=%d fmt=%#x w=%u lv=%u prev=%llu at=%p",
         GU(vka_frame()),GU(t->serial),t->mem,GU(t->L.size),id,t->d.format,t->d.width,t->d.levels,GU(prev->serial),prev->mem);
}
static void grid_upload(vka_img *im,const uint8_t *staged,size_t bytes) {
    if (!vka_grid_match(im) || im->par || !grid_line(0)) return;
    uint64_t from=vka_rp_prep_fence();
    if (!from) from=vka_rp_fence();
    int nz;
    uint64_t hash=grid_hash(staged,bytes,&nz);
    VLOG("grid f=%llu upload id=%llu mem=%p bytes=%zu nz=%d staged=%016llx fence=%llu",GU(vka_frame()),GU(im->serial),im->mem,bytes,nz,GU(hash),GU(from));
}

// Called under the same pool lifetime as the tracked upload. Never read a
// guest pointer from a completion callback. Decode only the copied snapshot.
static void grid_source(const vka_img *im,const tex_t *t,const uint8_t *c,int overlay,int first) {
    if (!vka_grid_match(im) || im->d.format!=0xd || im->levels!=9 || im->base ||
        im->layers!=1 || im->depth!=1 || im->f.bpb!=2 || im->vpool || !t->mem ||
        t->L.size!=0x34600 || im->L.size!=t->L.size || !grid_line(1)) return;
    uint8_t *buf=malloc(0x34600+260*260*2);
    if (!buf) return;
    uint64_t holes=dm_guest_read_mapped(buf,(uintptr_t)t->mem,t->L.size);
    int any=0,srcnz=0,valid=1;
    uint64_t raw=grid_hash(buf,t->L.size,&any);
    uint64_t src=c ? grid_hash(c,t->L.size,&srcnz) : raw;
    uint64_t hash=0,top=0;
    unsigned mask=0;
    for (unsigned i=0;i<9;i++) {
        unsigned w=260u>>i;
        if (nvn_deswizzle(&t->d,i,0,buf,buf+0x34600,w*2)) { valid=0; break; }
        int nz;
        uint64_t h=grid_hash(buf+0x34600,w*w*2,&nz);
        if (!i) top=h;
        mask|=(unsigned)nz<<i;
        hash=(hash^h)*0x100000001b3ull;
    }
    free(buf);
    size_t lo=0,hi=0;
    int dirty=im->span ? nvn_dirty_bounds_since(im->span,im->mem,im->L.size,im->stamp,&lo,&hi) : -1;
    VLOG("grid f=%llu source id=%llu mem=%p gen=%llu first=%d stamp=%llu dirty=%d lo=%#zx hi=%#zx holes=%llu raw=%016llx any=%d valid=%d nz=%#x top=%016llx hash=%016llx via=%s src=%016llx srcnz=%d",
         GU(vka_frame()),GU(im->serial),t->mem,GU(im->pgen),first,GU(im->stamp),dirty,lo,hi,GU(holes),GU(raw),any,valid,mask,GU(top),GU(hash),
         overlay?"overlay":c?"unmapped":"direct",GU(src),c?srcnz:any);
}

static int grid_reject(const vka_img *im, const char *why) {
    if (!vka_grid_enabled) return 0;
    grid_storage(im,why);
    if (vka_grid_match(im) && grid_line(1))
        VLOG("grid f=%llu reject id=%llu reason=%s gen=%llu mipgen=%llu first=%llu owned=%d stamp=%llu",
             GU(vka_frame()),GU(im->serial),why,GU(im->pgen),GU(im->mip_pgen),GU(im->gpu_first),im->gpu_owned,GU(im->stamp));
    return 0;
}

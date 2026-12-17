// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
// Bounded diagnostic controls, never a production GPU keep-alive workload.
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
#include "VulkanSupport.h"
#include <SDL2/SDL.h>
#include <QGuiApplication>
#include <QJsonDocument>
#include <QJsonObject>
#ifdef OGLRENDERER_ENABLED
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QOpenGLFunctions_4_3_Core>
#include <QOpenGLShaderProgram>
#endif
#include <array>
#include <cstdio>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

using namespace melonDS;
namespace
{
constexpr u32 Words=65536, Iterations=32;
constexpr VkDeviceSize Bytes=Words*sizeof(u32);
const char* Shader=R"(
layout(local_size_x=64) in;
layout(std430,binding=0) restrict buffer Work {uint words[];} data;
layout(std430,binding=1) restrict readonly buffer Params {uint iterations;} params;
void main(){uint i=gl_GlobalInvocationID.x,v=data.words[i];
    for(uint j=0u;j<params.iterations;++j){v^=v>>13u;v=v*1664525u+1013904223u;v^=v<<7u;}
    data.words[i]=v;}
)";
u64 Now(){return SDL_GetPerformanceCounter();}
u64 CPUTime(bool thread){
#ifdef _WIN32
    FILETIME a,b,k,u;const bool ok=thread?GetThreadTimes(GetCurrentThread(),&a,&b,&k,&u):GetProcessTimes(GetCurrentProcess(),&a,&b,&k,&u);
    if(ok)return ((((u64)k.dwHighDateTime<<32)|k.dwLowDateTime)+(((u64)u.dwHighDateTime<<32)|u.dwLowDateTime))*100;
#endif
    return 0;
}
double Micros(u64 ticks){return double(ticks)*1e6/SDL_GetPerformanceFrequency();}
void Require(bool condition,const char* message){if(!condition)throw std::runtime_error(message);}
std::vector<u32> Initial(){std::vector<u32> values(Words);for(u32 i=0;i<Words;++i)values[i]=(i*2654435761u)^0x12345678u;return values;}
struct Backend
{
    bool QueriesEnabled=true;
    double EncodeUS=0,CompletionUS=0,ComputeNS=0;
    virtual ~Backend()=default;
    virtual bool Init()=0;
    virtual void Batch(u32 count,const std::string& mode)=0;
    virtual std::vector<u32> Download()=0;
};
struct VKBackend:Backend
{
    Vulkan::Context Context;
    Vulkan::Buffer Work,Host,Params;
    std::vector<u32> HostMirror=std::vector<u32>(Words);
    VkDescriptorSetLayout SetLayout{};VkDescriptorPool Pool{};VkDescriptorSet Set{};
    VkPipelineLayout Layout{};VkPipeline Pipeline{};VkCommandBuffer Command{};
    VkFence Fence{};VkQueryPool Queries{};double Period=0;u64 TimestampMask=~u64{0};
    bool Recorded=false;
    ~VKBackend(){const auto d=Context.GetDevice();if(!d)return;vkDeviceWaitIdle(d);
        if(Queries)vkDestroyQueryPool(d,Queries,nullptr);if(Fence)vkDestroyFence(d,Fence,nullptr);
        if(Command)vkFreeCommandBuffers(d,Context.GetCommandPool(),1,&Command);
        if(Pipeline)vkDestroyPipeline(d,Pipeline,nullptr);if(Layout)vkDestroyPipelineLayout(d,Layout,nullptr);
        if(Pool)vkDestroyDescriptorPool(d,Pool,nullptr);if(SetLayout)vkDestroyDescriptorSetLayout(d,SetLayout,nullptr);
        Vulkan::DestroyBuffer(d,Work);Vulkan::DestroyBuffer(d,Host);Vulkan::DestroyBuffer(d,Params);}
    void Begin(bool reusable=false){Require(vkResetCommandBuffer(Command,0)==VK_SUCCESS,"reset command");
        const VkCommandBufferBeginInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,nullptr,reusable?0u:VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,nullptr};
        Require(vkBeginCommandBuffer(Command,&info)==VK_SUCCESS,"begin command");}
    void Barrier(VkPipelineStageFlags source,VkAccessFlags access,VkPipelineStageFlags destination,VkAccessFlags needed){
        const VkMemoryBarrier b{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,access,needed};
        vkCmdPipelineBarrier(Command,source,destination,0,1,&b,0,nullptr,0,nullptr);}
    void Submit(bool end=true){if(end)Require(vkEndCommandBuffer(Command)==VK_SUCCESS,"end command");
        Require(vkResetFences(Context.GetDevice(),1,&Fence)==VK_SUCCESS,"reset fence");
        VkSubmitInfo info{VK_STRUCTURE_TYPE_SUBMIT_INFO};info.commandBufferCount=1;info.pCommandBuffers=&Command;
        Require(vkQueueSubmit(Context.GetQueue(),1,&info,Fence)==VK_SUCCESS,"queue submit");}
    void Wait(const std::string& mode){
        if(mode=="spin"){VkResult result;do{result=vkGetFenceStatus(Context.GetDevice(),Fence);}while(result==VK_NOT_READY);Require(result==VK_SUCCESS,"poll fence");}
        else if(mode=="finish")Require(vkQueueWaitIdle(Context.GetQueue())==VK_SUCCESS,"queue idle");
        else Require(vkWaitForFences(Context.GetDevice(),1,&Fence,VK_TRUE,UINT64_MAX)==VK_SUCCESS,"wait fence");}
    bool Init()override{
        if(!Context.Init())return false;const auto d=Context.GetDevice();
        VkPhysicalDeviceProperties props;vkGetPhysicalDeviceProperties(Context.GetPhysicalDevice(),&props);Period=props.limits.timestampPeriod;
        u32 families=0;vkGetPhysicalDeviceQueueFamilyProperties(Context.GetPhysicalDevice(),&families,nullptr);
        std::vector<VkQueueFamilyProperties> queues(families);vkGetPhysicalDeviceQueueFamilyProperties(Context.GetPhysicalDevice(),&families,queues.data());
        const u32 timestampBits=queues[Context.GetQueueFamily()].timestampValidBits;
        if(QueriesEnabled&&!timestampBits)return false;
        if(timestampBits&&timestampBits<64)TimestampMask=(u64{1}<<timestampBits)-1;
        Require(Vulkan::CreateDeviceBuffer(Context,Work,Bytes,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_SRC_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT),"work buffer");
        Require(Vulkan::CreateHostBuffer(Context,Host,Bytes,VK_BUFFER_USAGE_TRANSFER_SRC_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT,VK_MEMORY_PROPERTY_HOST_CACHED_BIT),"host buffer");
        Require(Vulkan::CreateDeviceBuffer(Context,Params,sizeof(u32),VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT),"parameter buffer");
        const VkDescriptorSetLayoutBinding bindings[]={{0,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr},{1,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr}};
        const VkDescriptorSetLayoutCreateInfo setInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,nullptr,0,2,bindings};
        Require(vkCreateDescriptorSetLayout(d,&setInfo,nullptr,&SetLayout)==VK_SUCCESS,"set layout");
        const VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,2};
        const VkDescriptorPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,nullptr,0,1,1,&size};
        Require(vkCreateDescriptorPool(d,&poolInfo,nullptr,&Pool)==VK_SUCCESS,"pool");
        const VkDescriptorSetAllocateInfo allocate{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,nullptr,Pool,1,&SetLayout};
        Require(vkAllocateDescriptorSets(d,&allocate,&Set)==VK_SUCCESS,"set");
        const VkDescriptorBufferInfo buffers[]={{Work.Handle,0,Bytes},{Params.Handle,0,sizeof(u32)}};
        VkWriteDescriptorSet writes[2]{};for(u32 i=0;i<2;++i){writes[i]={VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,Set,i,0,1,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,nullptr,&buffers[i],nullptr};}
        vkUpdateDescriptorSets(d,2,writes,0,nullptr);
        const VkPipelineLayoutCreateInfo layoutInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,nullptr,0,1,&SetLayout,0,nullptr};
        Require(vkCreatePipelineLayout(d,&layoutInfo,nullptr,&Layout)==VK_SUCCESS,"pipeline layout");
        Pipeline=Vulkan::CreateComputePipeline(Context,Layout,std::string("#version 450\n")+Shader,"ClockProbe");Require(Pipeline!=VK_NULL_HANDLE,"pipeline");
        const VkCommandBufferAllocateInfo commandInfo{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,nullptr,Context.GetCommandPool(),VK_COMMAND_BUFFER_LEVEL_PRIMARY,1};
        Require(vkAllocateCommandBuffers(d,&commandInfo,&Command)==VK_SUCCESS,"command allocation");
        const VkFenceCreateInfo fenceInfo{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};Require(vkCreateFence(d,&fenceInfo,nullptr,&Fence)==VK_SUCCESS,"fence");
        const VkQueryPoolCreateInfo queryInfo{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,nullptr,0,VK_QUERY_TYPE_TIMESTAMP,2,0};
        if(QueriesEnabled)Require(vkCreateQueryPool(d,&queryInfo,nullptr,&Queries)==VK_SUCCESS,"queries");
        const auto initial=Initial();std::memcpy(Host.Mapped,initial.data(),Bytes);Begin();
        Barrier(VK_PIPELINE_STAGE_HOST_BIT,VK_ACCESS_HOST_WRITE_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_ACCESS_TRANSFER_READ_BIT);
        const VkBufferCopy copy{0,0,Bytes};vkCmdCopyBuffer(Command,Host.Handle,Work.Handle,1,&copy);Submit();Wait("block");
        *static_cast<u32*>(Host.Mapped)=Iterations;Begin();
        Barrier(VK_PIPELINE_STAGE_HOST_BIT,VK_ACCESS_HOST_WRITE_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_ACCESS_TRANSFER_READ_BIT);
        const VkBufferCopy parameters{0,0,sizeof(u32)};vkCmdCopyBuffer(Command,Host.Handle,Params.Handle,1,&parameters);Submit();Wait("block");return true;
    }
    void Batch(u32 count,const std::string& mode)override{
        const auto start=Now();const bool record=mode!="reuse"||!Recorded;
        if(record){Begin(mode=="reuse");if(QueriesEnabled)vkCmdResetQueryPool(Command,Queries,0,2);
        Barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT|VK_PIPELINE_STAGE_TRANSFER_BIT|VK_PIPELINE_STAGE_HOST_BIT,
            VK_ACCESS_SHADER_WRITE_BIT|VK_ACCESS_TRANSFER_WRITE_BIT|VK_ACCESS_TRANSFER_READ_BIT|VK_ACCESS_HOST_WRITE_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT);
        if(QueriesEnabled)vkCmdWriteTimestamp(Command,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,Queries,0);
        vkCmdBindPipeline(Command,VK_PIPELINE_BIND_POINT_COMPUTE,Pipeline);
        vkCmdBindDescriptorSets(Command,VK_PIPELINE_BIND_POINT_COMPUTE,Layout,0,1,&Set,0,nullptr);
        for(u32 i=0;i<count;++i){vkCmdDispatch(Command,Words/64,1,1);
            Barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_ACCESS_SHADER_WRITE_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT);}
        if(QueriesEnabled)vkCmdWriteTimestamp(Command,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,Queries,1);
        if(mode=="readback")CopyOut();}
        Submit(record);Recorded=true;const auto submitted=Now();Wait(mode);
        if(mode=="readback")std::memcpy(HostMirror.data(),Host.Mapped,Bytes);
        const auto done=Now();
        if(QueriesEnabled){u64 times[2];Require(vkGetQueryPoolResults(Context.GetDevice(),Queries,0,2,sizeof(times),times,sizeof(u64),VK_QUERY_RESULT_64_BIT)==VK_SUCCESS,"query results");ComputeNS=double((times[1]-times[0])&TimestampMask)*Period;}
        EncodeUS=Micros(submitted-start);CompletionUS=Micros(done-submitted);
    }
    void CopyOut(){Barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_ACCESS_SHADER_WRITE_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_ACCESS_TRANSFER_READ_BIT);
        const VkBufferCopy copy{0,0,Bytes};vkCmdCopyBuffer(Command,Work.Handle,Host.Handle,1,&copy);
        Barrier(VK_PIPELINE_STAGE_TRANSFER_BIT,VK_ACCESS_TRANSFER_WRITE_BIT,VK_PIPELINE_STAGE_HOST_BIT,VK_ACCESS_HOST_READ_BIT);}
    std::vector<u32> Download()override{Begin();CopyOut();Submit();Wait("block");
        const auto* words=static_cast<const u32*>(Host.Mapped);return {words,words+Words};}
};
#ifdef OGLRENDERER_ENABLED
struct GLBackend:Backend
{
    QOffscreenSurface Surface;QOpenGLContext Context;QOpenGLFunctions_4_3_Core F;QOpenGLShaderProgram Program;
    GLuint Buffers[2]{},Queries[2]{};std::vector<u32> Host=std::vector<u32>(Words);bool FunctionsReady=false;
    ~GLBackend(){if(FunctionsReady&&Context.makeCurrent(&Surface)){F.glDeleteBuffers(2,Buffers);F.glDeleteQueries(2,Queries);}}
    bool Init()override{
        QSurfaceFormat format;format.setVersion(4,3);format.setProfile(QSurfaceFormat::CoreProfile);Context.setFormat(format);
        if(!Context.create())return false;Surface.setFormat(Context.format());Surface.create();
        if(!Context.makeCurrent(&Surface)||!F.initializeOpenGLFunctions())return false;
        FunctionsReady=true;
        Require(Program.addShaderFromSourceCode(QOpenGLShader::Compute,(std::string("#version 430\n")+Shader).c_str())&&Program.link(),"GL shader");
        F.glGenBuffers(2,Buffers);const auto initial=Initial();
        F.glBindBuffer(GL_SHADER_STORAGE_BUFFER,Buffers[0]);F.glBufferData(GL_SHADER_STORAGE_BUFFER,Bytes,initial.data(),GL_DYNAMIC_COPY);F.glBindBufferBase(GL_SHADER_STORAGE_BUFFER,0,Buffers[0]);
        const u32 iterations=Iterations;F.glBindBuffer(GL_SHADER_STORAGE_BUFFER,Buffers[1]);F.glBufferData(GL_SHADER_STORAGE_BUFFER,sizeof(iterations),&iterations,GL_STATIC_DRAW);F.glBindBufferBase(GL_SHADER_STORAGE_BUFFER,1,Buffers[1]);
        if(QueriesEnabled)F.glGenQueries(2,Queries);Program.bind();F.glFinish();return true;
    }
    void Batch(u32 count,const std::string& mode)override{
        const auto start=Now();if(QueriesEnabled)F.glQueryCounter(Queries[0],GL_TIMESTAMP);
        for(u32 i=0;i<count;++i){F.glDispatchCompute(Words/64,1,1);F.glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT|GL_BUFFER_UPDATE_BARRIER_BIT);}
        if(QueriesEnabled)F.glQueryCounter(Queries[1],GL_TIMESTAMP);const auto fence=F.glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE,0);F.glFlush();const auto submitted=Now();
        if(mode=="readback"){F.glBindBuffer(GL_SHADER_STORAGE_BUFFER,Buffers[0]);F.glGetBufferSubData(GL_SHADER_STORAGE_BUFFER,0,Bytes,Host.data());}
        if(mode=="finish")F.glFinish();
        else {GLenum result;do{result=F.glClientWaitSync(fence,0,mode=="spin"?0:1000000000ull);}while(result==GL_TIMEOUT_EXPIRED);
            Require(result==GL_ALREADY_SIGNALED||result==GL_CONDITION_SATISFIED,"GL fence");}
        const auto done=Now();F.glDeleteSync(fence);
        if(QueriesEnabled){GLuint64 first,last;F.glGetQueryObjectui64v(Queries[0],GL_QUERY_RESULT,&first);F.glGetQueryObjectui64v(Queries[1],GL_QUERY_RESULT,&last);ComputeNS=double(last-first);}
        Require(F.glGetError()==GL_NO_ERROR,"GL error");EncodeUS=Micros(submitted-start);CompletionUS=Micros(done-submitted);
    }
    std::vector<u32> Download()override{F.glBindBuffer(GL_SHADER_STORAGE_BUFFER,Buffers[0]);F.glGetBufferSubData(GL_SHADER_STORAGE_BUFFER,0,Bytes,Host.data());Require(F.glGetError()==GL_NO_ERROR,"GL download");return Host;}
};
#endif
}

int RunRendererClockProbe(int argc,char** argv)
{
    try{
        Require(argc>=2&&argc<=4,"usage: --test-renderer-clocks gl|vulkan block|spin|batch|paced|pace1k|pace4k|pace8k|readback|finish|reuse [seconds] [noqueries]");
        Require(argc<4||std::string(argv[3])=="noqueries","unknown query option");
        const std::string api=argv[0],mode=argv[1];const double seconds=argc>2?std::stod(argv[2]):6.0;
        Require(seconds>0&&seconds<=30,"duration must be 0..30 seconds");
        Require(mode=="block"||mode=="spin"||mode=="batch"||mode=="paced"||mode=="pace1k"||mode=="pace4k"||mode=="pace8k"||mode=="readback"||mode=="finish"||mode=="reuse","unknown mode");
        int appArgc=1;char name[]="renderer-clock-probe";char* appArgv[]{name,nullptr};QGuiApplication app(appArgc,appArgv);
        std::unique_ptr<Backend> backend;
        if(api=="vulkan")backend=std::make_unique<VKBackend>();
#ifdef OGLRENDERER_ENABLED
        if(api=="gl")backend=std::make_unique<GLBackend>();
#endif
        Require(bool(backend),"unsupported API");backend->QueriesEnabled=argc<=3||std::string(argv[3])!="noqueries";if(!backend->Init())return 77;
        const auto frequency=SDL_GetPerformanceFrequency();u64 total=0,batches=0,dispatches=0;
        double encode=0,completion=0,compute=0;u64 start=0,end=0,cpu=0,threadCPU=0;
        const u32 count=mode=="batch"?16:1;
        const u32 pace=mode=="pace1k"?1000:mode=="pace4k"?4000:mode=="pace8k"?8000:(mode=="paced"||mode=="readback")?250:0;
        for(int phase=0;phase<2;++phase){const auto begin=Now();const auto deadline=begin+u64((phase?seconds:2.0)*frequency);auto next=begin;
            if(phase){start=begin;cpu=CPUTime(false);threadCPU=CPUTime(true);}
            while(Now()<deadline){backend->Batch(count,mode);total+=count;
                if(phase){++batches;dispatches+=count;encode+=backend->EncodeUS;completion+=backend->CompletionUS;compute+=backend->ComputeNS;}
                // A fixed CPU-limited cadence without OS sleep/timer rounding.
                // This is a diagnostic CPU delay, not useful renderer work.
                if(pace){next+=frequency/pace;while(Now()<next){}}
            }
            if(phase){end=Now();cpu=CPUTime(false)-cpu;threadCPU=CPUTime(true)-threadCPU;}
        }
        const auto output=backend->Download();const auto initial=Initial();
        for(u32 index:{0u,17u,1023u,Words-1}){u32 value=initial[index];
            for(u64 j=0;j<total*Iterations;++j){value^=value>>13;value=value*1664525u+1013904223u;value^=value<<7;}
            Require(output[index]==value,"GPU output differs from independent uint32 reference");}
        const QJsonObject result{{"api",QString::fromStdString(api)},{"mode",QString::fromStdString(mode)},
            {"startCounter",QString::number(start)},{"endCounter",QString::number(end)},{"frequency",QString::number(frequency)},
            {"batches",double(batches)},{"dispatches",double(dispatches)},{"totalDispatches",double(total)},
            {"wallSeconds",double(end-start)/frequency},{"encodeUS",encode},{"completionUS",completion},
            {"computeSpanNS",compute},{"words",int(Words)},{"iterations",int(Iterations)},{"validated",true}};
        auto report=result;report["queriesEnabled"]=backend->QueriesEnabled;report["processCPUSeconds"]=double(cpu)/1e9;report["threadCPUSeconds"]=double(threadCPU)/1e9;
        std::printf("CLOCK_PROBE,%s\n",QJsonDocument(report).toJson(QJsonDocument::Compact).constData());return 0;
    }catch(const std::exception& e){std::fprintf(stderr,"Clock probe: %s\n",e.what());return 1;}
}

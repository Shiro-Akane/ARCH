/** Configure, Cancel and Build publish operation status immediately. An
 * older status read can still finish later, including its event log or
 * project refresh. Keep one sequence per operation channel and project.
 */
export class BuildStatusRequests {
    private revision = 0;
    private active = false;

    poll() {
        const revision = this.revision;
        return () => !this.active && this.revision === revision;
    }

    begin() {
        if (this.active) return;
        this.active = true;
        const revision = ++this.revision;
        const current = () => revision === this.revision;
        return { current, finish: () => current() && this.reset() };
    }

    reset() {
        const pending = this.active;
        this.active = false;
        ++this.revision;
        return pending;
    }
}

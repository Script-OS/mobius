export interface SavableDocument {
    save(): PromiseLike<boolean>;
}

export async function saveDocumentForCommand(document: SavableDocument): Promise<void> {
    const saved = await document.save();
    if (!saved)
        throw new Error('无法保存当前 Mobius 文档。');
}
